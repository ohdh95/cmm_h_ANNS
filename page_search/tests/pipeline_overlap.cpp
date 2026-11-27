#include "cmmh_aligned_file_reader.h"
#include "pq_flash_index.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <numa.h>

struct Observation {
  std::mutex mutex;
  std::condition_variable ready;
  bool pending = false;
  size_t distances_while_pending = 0, overlapping_rounds = 0;
  size_t helper_loads = 0, caller_loads = 0, helper_pages_entered = 0, expected_helpers = 0;
  uint64_t caller_offset = 0;
  const volatile uint8_t *base = nullptr;
  std::thread::id search_thread = std::this_thread::get_id();
} observed;

namespace diskann {
void test_pipeline_distance(unsigned) {
  std::lock_guard<std::mutex> lock(observed.mutex);
  if (std::this_thread::get_id() != observed.search_thread)
    throw std::runtime_error("distance calculation moved to a helper");
  if (observed.pending) ++observed.distances_while_pending;
}
}

class ObservedReader : public AlignedFileReader {
 public:
  explicit ObservedReader(std::shared_ptr<AlignedFileReader> reader) : reader_(std::move(reader)) {}
  IOContext &get_ctx() override { return reader_->get_ctx(); }
  void register_thread() override { reader_->register_thread(); }
  void deregister_thread() override { reader_->deregister_thread(); }
  void deregister_all_threads() override { reader_->deregister_all_threads(); }
  void open(const std::string &path) override { reader_->open(path); }
  void close() override { reader_->close(); }
  void read(std::vector<AlignedRead> &reqs, IOContext &ctx, bool async = false) override {
    reader_->read(reqs, ctx, async);
  }
  int submit_reqs(std::vector<AlignedRead> &reqs, IOContext &ctx) override {
    { std::lock_guard<std::mutex> lock(observed.mutex);
      observed.pending = true; observed.distances_while_pending = 0; }
    return reader_->submit_reqs(reqs, ctx);
  }
  void get_events(IOContext &ctx, int count) override {
    { std::lock_guard<std::mutex> lock(observed.mutex);
      if (observed.distances_while_pending) ++observed.overlapping_rounds;
      observed.pending = false; }
    observed.ready.notify_all();
    reader_->get_events(ctx, count);
  }
  bool supports_direct_loads() const override { return true; }
  const char *memory_address(uint64_t offset, uint64_t bytes) const override {
    return reader_->memory_address(offset, bytes);
  }
  int prepare_beam(const std::vector<MemoryPage> &pages, IOContext &ctx) override {
    { std::lock_guard<std::mutex> lock(observed.mutex);
      observed.pending = pages.size() > 1; observed.distances_while_pending = 0;
      observed.helper_pages_entered = 0; observed.expected_helpers = pages.empty() ? 0 : pages.size() - 1;
      observed.caller_offset = pages.empty() ? 0 : pages[0].offset; }
    return reader_->prepare_beam(pages, ctx);
  }
  void wait_beam(IOContext &ctx, int count) override {
    { std::lock_guard<std::mutex> lock(observed.mutex);
      if (observed.distances_while_pending) ++observed.overlapping_rounds;
      observed.pending = false; }
    observed.ready.notify_all();
    reader_->wait_beam(ctx, count);
  }
 private:
  std::shared_ptr<AlignedFileReader> reader_;
};

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const std::string prefix = argv[1], disk = prefix + "_disk.index";
  int node = 0;
  while (node <= numa_max_node() && !numa_bitmask_isbitset(numa_all_nodes_ptr, node)) ++node;
  auto backing = std::make_shared<diskann::CmmhIndexBacking>(node, std::filesystem::file_size(disk));
  backing->stage_file(disk);
  observed.base = reinterpret_cast<const volatile uint8_t *>(backing->data());
  auto touch = [](const volatile uint8_t *address) -> uint8_t {
    std::unique_lock<std::mutex> lock(observed.mutex);
    const uint64_t offset = address - observed.base;
    if (std::this_thread::get_id() == observed.search_thread) {
      if (offset / 4096 != observed.caller_offset / 4096)
        throw std::runtime_error("caller loaded a helper's page");
      ++observed.caller_loads;
      if (!observed.ready.wait_for(lock, std::chrono::seconds(5), [] {
            return observed.helper_pages_entered == observed.expected_helpers;
          })) throw std::runtime_error("helpers were not started before caller load");
    } else {
      if (offset / 4096 == observed.caller_offset / 4096)
        throw std::runtime_error("helper loaded the caller's page");
      ++observed.helper_loads;
      if (offset % 4096 == 0) { ++observed.helper_pages_entered; observed.ready.notify_all(); }
      if (!observed.ready.wait_for(lock, std::chrono::seconds(5), [] { return !observed.pending; }))
        throw std::runtime_error("caller joined helpers before pipeline computation");
    }
    lock.unlock(); return *address;
  };
  auto beam_reader = std::make_shared<CmmhAlignedFileReader>(backing, 3, -1,
      CmmhAlignedFileReader::Copy{}, touch);
  std::shared_ptr<AlignedFileReader> reader = std::make_shared<ObservedReader>(beam_reader);
  diskann::PQFlashIndex<float> index(reader, true);
  if (index.load(1, prefix.c_str(), disk)) return 1;
  float *queries = nullptr; size_t n, dim, aligned;
  diskann::load_aligned_bin<float>(prefix + "_query.bin", queries, n, dim, aligned);
  const uint64_t copies_before = beam_reader->copied_bytes();
  for (size_t i = 0; i < n; ++i) {
    uint64_t ids[10]; float distances[10];
    index.page_search(queries + i * aligned, 10, 0, 25, ids, distances, 4, 100, false, 0.3f);
  }
  diskann::aligned_free(queries);
  if (beam_reader->copied_bytes() != copies_before) throw std::runtime_error("pipeline copied graph pages");
  if (!observed.overlapping_rounds || !observed.helper_loads || !observed.caller_loads || beam_reader->helper_count() != 3)
    throw std::runtime_error("no measured search-loop overlap");
  std::cout << "PASS actual search loop: previous-page distance computation before current beam completion, rounds="
            << observed.overlapping_rounds << " main_readers=1 helpers=3 pipeline_workers=0 page_copy_bytes=0\n";
}
