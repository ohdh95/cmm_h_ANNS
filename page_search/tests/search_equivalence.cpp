#include "cmmh_aligned_file_reader.h"
#include "linux_aligned_file_reader.h"
#include "pq_flash_index.h"
#include <filesystem>
#include <iostream>
#include <numa.h>

using Trace = std::vector<std::vector<uint64_t>>;
class RecordingReader : public AlignedFileReader {
 public:
  explicit RecordingReader(std::shared_ptr<AlignedFileReader> inner) : inner_(std::move(inner)) {}
  Trace trace;
  IOContext &get_ctx() override { return inner_->get_ctx(); }
  void register_thread() override { inner_->register_thread(); }
  void deregister_thread() override { inner_->deregister_thread(); }
  void deregister_all_threads() override { inner_->deregister_all_threads(); }
  void open(const std::string &path) override { inner_->open(path); }
  void close() override { inner_->close(); }
  void read(std::vector<AlignedRead> &reqs, IOContext &ctx, bool async = false) override { inner_->read(reqs, ctx, async); }
  int submit_reqs(std::vector<AlignedRead> &reqs, IOContext &ctx) override {
    std::vector<uint64_t> offsets;
    for (auto &req : reqs) { offsets.push_back(req.offset); offsets.push_back(req.len); }
    trace.push_back(offsets);
    return inner_->submit_reqs(reqs, ctx);
  }
  void get_events(IOContext &ctx, int count) override { inner_->get_events(ctx, count); }
  bool supports_direct_loads() const override { return inner_->supports_direct_loads(); }
  const char *memory_address(uint64_t offset, uint64_t bytes) const override {
    return inner_->memory_address(offset, bytes);
  }
  int prepare_beam(const std::vector<MemoryPage> &pages, IOContext &ctx) override {
    std::vector<uint64_t> offsets;
    for (const auto &page : pages) { offsets.push_back(page.offset); offsets.push_back(4096); }
    trace.push_back(offsets); // Compare logical pages, not physical transfer bytes.
    return inner_->prepare_beam(pages, ctx);
  }
  void wait_beam(IOContext &ctx, int count) override { inner_->wait_beam(ctx, count); }
 private:
  std::shared_ptr<AlignedFileReader> inner_;
};
struct Answer {
  std::vector<uint64_t> ids;
  std::vector<float> distances;
  std::vector<unsigned> work;
  Trace requests;
  bool operator==(const Answer &other) const {
    return ids == other.ids && distances == other.distances && work == other.work && requests == other.requests;
  }
};
template<class T> void check(const std::string &prefix) {
  const std::string disk = prefix + "_disk.index";
  int node = 0;
  while (node <= numa_max_node() && !numa_bitmask_isbitset(numa_all_nodes_ptr, node)) ++node;
  auto backing = std::make_shared<diskann::CmmhIndexBacking>(node, std::filesystem::file_size(disk));
  backing->stage_file(disk);
  const std::vector<char> original(backing->data(), backing->data() + backing->active_bytes());
  T *queries = nullptr; size_t count, dim, aligned;
  diskann::load_aligned_bin<T>(prefix + "_query.bin", queries, count, dim, aligned);
  for (unsigned width : {1u, 2u, 4u}) {
    std::vector<Answer> reference;
    const std::vector<int> modes = width == 1 ? std::vector<int>{-1, 0}
                                             : std::vector<int>{-1, 0, static_cast<int>(width - 1)};
    for (int helpers : modes) {
      std::shared_ptr<AlignedFileReader> backend;
      if (helpers < 0) backend = std::make_shared<LinuxAlignedFileReader>();
      else backend = std::make_shared<CmmhAlignedFileReader>(backing, helpers);
      auto recorder = std::make_shared<RecordingReader>(backend);
      std::shared_ptr<AlignedFileReader> reader = recorder;
      diskann::PQFlashIndex<T> index(reader, true, diskann::Metric::L2);
      if (index.load(1, prefix.c_str(), disk)) throw std::runtime_error("load failed");
      size_t case_id = 0;
      for (bool cached : {false, true}) {
        if (cached) { std::vector<uint32_t> nodes{0, 3, 17}; index.load_cache_list(nodes); }
        for (float sigma : {0.0f, 0.3f, 1.0f})
        for (unsigned L : {10u, 25u})
        for (unsigned limit : {1u, 4u, 100u})
        for (size_t q = 0; q < count; ++q) {
          Answer answer; answer.ids.resize(1); answer.distances.resize(1);
          diskann::QueryStats stats;
          recorder->trace.clear();
          auto *memory = dynamic_cast<CmmhAlignedFileReader *>(backend.get());
          const uint64_t copies_before = memory ? memory->copied_bytes() : 0;
          index.page_search(queries + q * aligned, 1, 0, L, answer.ids.data(), answer.distances.data(),
                            width, limit, false, sigma, &stats);
          if (memory && memory->copied_bytes() != copies_before)
            throw std::runtime_error("direct query copied graph pages");
          answer.work = {stats.n_ios, stats.n_4k, stats.n_cmps, stats.n_hops, stats.n_cache_hits};
          answer.requests = recorder->trace;
          if (helpers < 0) reference.push_back(answer);
          else if (!(answer == reference.at(case_id)))
            throw std::runtime_error("SSD/CMM-H path/result/work mismatch at case " + std::to_string(case_id));
          ++case_id;
        }
      }
      std::cout << "EQUIVALENT width=" << width << " helpers=" << helpers << " cases=" << case_id << "\n";
    }
  }
  if (std::memcmp(original.data(), backing->data(), original.size())) throw std::runtime_error("search mutated CMM-H backing");
  diskann::aligned_free(queries);
}
int main(int argc, char **argv) {
  if (argc != 3) return 2;
  const std::string type = argv[2];
  if (type == "float") check<float>(argv[1]);
  else if (type == "int8") check<int8_t>(argv[1]);
  else if (type == "uint8") check<uint8_t>(argv[1]);
  else return 2;
}
