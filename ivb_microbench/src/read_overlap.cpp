#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <immintrin.h>
#include <iostream>
#include <linux/mempolicy.h>
#include <mutex>
#include <numeric>
#include <pthread.h>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr unsigned workers = 4;
constexpr size_t page_bytes = 4096;
namespace fs = std::filesystem;

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

uint64_t now_ns() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &ts)) throw std::runtime_error("clock_gettime failed");
    return uint64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

uint64_t page_value(uint64_t seed, size_t index) {
    uint64_t x = seed + uint64_t(index) * 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return (x ^ (x >> 31)) | 1;
}

void pin(unsigned cpu) {
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    require(pthread_setaffinity_np(pthread_self(),sizeof(mask),&mask)==0 &&
            sched_getcpu()==static_cast<int>(cpu), "CPU affinity check failed");
}

template <typename Check>
void await(Check check, const std::atomic<bool> &stop) {
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (!check()) {
        for (unsigned i=0;i<128;++i) {
            if (check()) return;
            _mm_pause();
        }
        require(!stop.load(std::memory_order_relaxed), "worker stopped");
        require(std::chrono::steady_clock::now()<deadline, "batch gate timed out");
    }
}

class Pages {
public:
    Pages(size_t pages, unsigned node, uint64_t seed, bool bind) : bytes_(pages*page_bytes) {
        home_=mmap(nullptr,bytes_+2*page_bytes,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (home_==MAP_FAILED) throw std::runtime_error("page allocation failed");
        data_=static_cast<unsigned char *>(home_)+page_bytes;
        try {
            require(mprotect(data_,bytes_,PROT_READ|PROT_WRITE)==0, "cannot enable backing");
            if (madvise(data_,bytes_,MADV_NOHUGEPAGE) != 0) {
                // The current Cylon guest omits madvise(2) but supports the
                // process-wide THP disable switch before pages are faulted in.
                require(prctl(PR_GET_THP_DISABLE,0L,0L,0L,0L)==1,
                        "cannot establish 4 KiB backing without THP");
            }
            if (bind) {
                constexpr unsigned bits=sizeof(unsigned long)*8;
                const unsigned max_node=node+2;
                std::vector<unsigned long> mask((max_node+bits-1)/bits);
                mask[node/bits] = 1UL<<(node%bits);
                require(syscall(SYS_mbind,data_,bytes_,MPOL_BIND,mask.data(),max_node,MPOL_MF_STRICT)==0,
                        "cannot bind backing to requested NUMA node");
            }
            for (size_t i=0;i<pages;++i) *at(i)=page_value(seed,i);
            // Pin only the benchmark buffer if the guest's existing allowance permits it.
            locked_=mlock(data_,bytes_)==0;
            for (size_t i=0;i<pages;++i) flush(i);
            _mm_mfence();
        } catch (...) { munmap(home_,bytes_+2*page_bytes); throw; }
    }
    Pages(const Pages &)=delete;
    Pages &operator=(const Pages &)=delete;
    ~Pages() { munmap(home_,bytes_+2*page_bytes); }
    volatile uint64_t *at(size_t page) const {
        return reinterpret_cast<volatile uint64_t *>(data_+page*page_bytes);
    }
    void flush(size_t page) const { _mm_clflush(data_+page*page_bytes); }
    const void *address() const { return data_; }
    size_t bytes() const { return bytes_; }
    bool locked() const { return locked_; }
private:
    size_t bytes_;
    void *home_;
    unsigned char *data_;
    bool locked_=false;
};

struct alignas(64) Sample { uint64_t begin=0,end=0,value=0; int cpu=-1; };
struct Batch { uint64_t release=0,last_end=0,seen=0; std::array<Sample,workers> samples; };
struct Run { std::string id; bool sequential,dram; unsigned repeat; size_t batches; };

class Session {
public:
    explicit Session(const std::array<unsigned,workers> &cpus) : cpus_(cpus) {
        try { for(unsigned i=0;i<workers;++i) team_[i]=std::thread([this,i] { worker(i); }); }
        catch (...) { shutdown(); throw; }
    }
    ~Session() { shutdown(); }
    void measure(const Run &request, const Pages &pages, const std::vector<size_t> &order,
                 std::vector<Batch> &result) {
        {
            std::lock_guard lock(mutex_);
            require(!stop_.load(), "worker initialization failed");
            request_=&request; pages_=&pages; order_=&order; result_=&result;
            ++job_;
        }
        jobs_.notify_all();
        for(size_t batch=0;batch<request.batches;++batch) {
            await([this] { return ready_.load(std::memory_order_acquire)==workers; },stop_);
            done_.store(0,std::memory_order_relaxed);
            turn_.store(0,std::memory_order_relaxed);
            result[batch].release=now_ns();
            go_.store(++epoch_,std::memory_order_release);
            await([this] { return done_.load(std::memory_order_acquire)==workers; },stop_);
            auto &record=result[batch];
            record.seen=now_ns();
            for(const auto &r:record.samples) record.last_end=std::max(record.last_end,r.end);
            ready_.store(0,std::memory_order_relaxed);
            recycled_.store(epoch_,std::memory_order_release);
        }
        // The next job can start only after all workers clear their current job pointers.
        await([this] { return ended_.load(std::memory_order_acquire)==workers; },stop_);
        ended_.store(0,std::memory_order_relaxed);
    }
private:
    void shutdown() {
        {
            std::lock_guard lock(mutex_);
            stop_.store(true);
        }
        jobs_.notify_all();
        for(auto &thread:team_) if(thread.joinable()) thread.join();
    }
    void worker(unsigned slot) {
        try {
            pin(cpus_[slot]);
            uint64_t prev_job=0, epoch=0;
            while(true) {
                std::unique_lock lock(mutex_);
                jobs_.wait(lock,[&] { return stop_.load() || job_!=prev_job; });
                if(stop_.load()) return;
                prev_job=job_;
                auto &request=*request_; auto &pages=*pages_; auto &order=*order_; auto &result=*result_;
                lock.unlock();
                for(size_t batch=0;batch<request.batches;++batch) {
                    const auto *target=pages.at(order[batch*workers+slot]);
                    ++epoch;
                    ready_.fetch_add(1,std::memory_order_acq_rel);
                    await([&] { return go_.load(std::memory_order_acquire)==epoch; },stop_);
                    if(request.sequential)
                        await([&] { return turn_.load(std::memory_order_acquire)==slot; },stop_);
                    Sample &sample=result[batch].samples[slot];
                    _mm_lfence();
                    sample.begin=now_ns();
                    _mm_lfence();
                    sample.value=*target;
                    _mm_lfence();
                    sample.end=now_ns();
                    sample.cpu=sched_getcpu();
                    if(request.sequential) turn_.store(slot+1,std::memory_order_release);
                    done_.fetch_add(1,std::memory_order_acq_rel);
                    await([&] { return recycled_.load(std::memory_order_acquire)==epoch; },stop_);
                }
                ended_.fetch_add(1,std::memory_order_acq_rel);
            }
        } catch (...) { stop_.store(true); jobs_.notify_all(); }
    }
    std::array<unsigned,workers> cpus_;
    std::array<std::thread,workers> team_;
    std::mutex mutex_;
    std::condition_variable jobs_;
    std::atomic<bool> stop_{false};
    alignas(64) std::atomic<unsigned> ready_{0};
    alignas(64) std::atomic<unsigned> done_{0};
    alignas(64) std::atomic<unsigned> turn_{0};
    alignas(64) std::atomic<unsigned> ended_{0};
    alignas(64) std::atomic<uint64_t> go_{0};
    alignas(64) std::atomic<uint64_t> recycled_{0};
    uint64_t job_=0,epoch_=0;
    const Run *request_=nullptr;
    const Pages *pages_=nullptr;
    const std::vector<size_t> *order_=nullptr;
    std::vector<Batch> *result_=nullptr;
};

void wait_gate(const char *gate) {
    std::string line;
    require(bool(std::getline(std::cin,line)) && line==gate,"unexpected controller gate");
}

struct Options {
    unsigned cmmh=UINT32_MAX,dram=UINT32_MAX,control=UINT32_MAX;
    size_t pages=32768,batches=4096;
    unsigned repeats=5;
    uint64_t seed=42;
    std::array<unsigned,workers> cpus{};
    fs::path output;
    bool have_workers=false, dram_only=false;
};

size_t number(const std::string &value) {
    require(!value.empty() && value.find_first_not_of("0123456789")==std::string::npos, "invalid number");
    return std::stoull(value);
}

unsigned bounded(const std::string &value,unsigned max) {
    auto n=number(value);
    require(n<=max,"argument exceeds supported batch, NUMA or CPU range");
    return static_cast<unsigned>(n);
}

Options options(int argc,char **argv) {
    Options o;
    for(int i=1;i<argc;++i) {
        std::string key=argv[i];
        if(key=="--dram-only") { o.dram_only=true; continue; }
        require(++i<argc,"missing option value");
        std::string val=argv[i];
        if(key=="--cmmh-node") o.cmmh=bounded(val,4095);
        else if(key=="--dram-node") o.dram=bounded(val,4095);
        else if(key=="--controller-cpu") o.control=bounded(val,CPU_SETSIZE-1);
        else if(key=="--pages") o.pages=bounded(val,262144);
        else if(key=="--batches") o.batches=bounded(val,65536);
        else if(key=="--repeats") o.repeats=bounded(val,50);
        else if(key=="--seed") o.seed=number(val);
        else if(key=="--output") o.output=val;
        else if(key=="--modes") require(val=="seq,par","the paired benchmark uses seq,par");
        else if(key=="--worker-cpus") {
            for(size_t j=0;j<workers;++j) {
                auto comma=val.find(',');
                require((j+1==workers)==(comma==std::string::npos),"expected four worker CPUs");
                o.cpus[j]=bounded(val.substr(0,comma),CPU_SETSIZE-1);
                if(comma!=std::string::npos) val.erase(0,comma+1);
            }
            o.have_workers=true;
        } else throw std::runtime_error("unknown option "+key);
    }
    std::set<unsigned> cpus(o.cpus.begin(),o.cpus.end()); cpus.insert(o.control);
    require(o.dram<=4095 && (o.dram_only || (o.cmmh<=4095 && o.cmmh!=o.dram)) && o.have_workers &&
            o.control<CPU_SETSIZE && cpus.size()==workers+1 && !o.output.empty(),"invalid CPU, NUMA or output selection");
    require(o.batches>=128 && o.batches*workers<=o.pages && o.repeats && sysconf(_SC_PAGESIZE)==page_bytes,
            "require 4 KiB pages and enough candidates for a 128-batch smoke test");
    return o;
}

void write_samples(const Options &o,const Run &run,const std::vector<size_t> &order,
                   const std::vector<Batch> &result) {
    std::ofstream batches(o.output/(run.id+"-batch_times.csv")), times(o.output/(run.id+"-worker_times.csv"));
    batches.exceptions(std::ios::badbit|std::ios::failbit);
    times.exceptions(std::ios::badbit|std::ios::failbit);
    const char *mode=run.sequential?"seq":"par";
    batches<<"run_id,mode,repeat,batch,release_ns,last_end_ns,observed_done_ns,batch_ns\n";
    times<<"run_id,mode,repeat,batch,worker,buffer_page,begin_ns,end_ns,value,cpu\n";
    for(size_t b=0;b<result.size();++b) {
        const auto &record=result[b];
        require(record.release<=record.last_end && record.last_end<=record.seen,"invalid guest time order");
        batches<<run.id<<','<<mode<<','<<run.repeat<<','<<b<<','<<record.release<<','<<record.last_end
               <<','<<record.seen<<','<<record.last_end-record.release<<'\n';
        for(unsigned w=0;w<workers;++w) {
            size_t page=order[b*workers+w];
            const auto &r=record.samples[w];
            require(r.value==page_value(o.seed,page) && r.cpu==static_cast<int>(o.cpus[w]) &&
                    record.release<=r.begin && r.begin<=r.end && r.end<=record.last_end,"bad load value, CPU or time");
            require(!run.sequential || w==0 || record.samples[w-1].end<=r.begin,"serial loads overlap");
            times<<run.id<<','<<mode<<','<<run.repeat<<','<<b<<','<<w<<','<<page<<','<<r.begin
                 <<','<<r.end<<','<<r.value<<','<<r.cpu<<'\n';
        }
    }
    batches.close();times.close();
}

std::vector<Run> runs(const Options &o) {
    std::vector<Run> items={{"mini-seq",true,false,0,4},{"mini-par",false,false,0,4},
        {"smoke-seq",true,false,0,128},{"smoke-par",false,false,0,128},
        {"traceoff-seq",true,false,0,128},{"traceoff-par",false,false,0,128},
        {"dram-seq",true,true,0,128},{"dram-par",false,true,0,128}};
    for(unsigned r=1;r<=o.repeats;++r) for(bool seq:{r%2==1,r%2==0})
        items.push_back({"r"+std::to_string(r)+(seq?"-seq":"-par"),seq,false,r,o.batches});
    return items;
}
} // namespace

int main(int argc,char **argv) {
    try {
        const auto o=options(argc,argv);
        pin(o.control);
        require(prctl(PR_SET_THP_DISABLE,1L,0L,0L,0L)==0, "cannot disable process-wide THP");
        require(fs::is_directory(o.output),"output directory must already exist");
        Pages target(o.pages,o.dram_only?o.dram:o.cmmh,o.seed,!o.dram_only);
        Pages dram(o.pages,o.dram,o.seed,false);
        Session session(o.cpus);
        std::cout<<"IVB_ENV address="<<target.address()<<" bytes="<<target.bytes()<<" mlocked="<<target.locked()
                 <<" controller_cpu="<<o.control<<" controller_tid="<<syscall(SYS_gettid)<<std::endl;
        std::vector<size_t> order(o.batches*workers);
        if(!o.dram_only) {
            std::cout<<"PROBE_READY case=calibration"<<std::endl;
            wait_gate("GO");
            for(size_t i=0;i<o.pages;++i) {
                const uint64_t value=*target.at(i);
                _mm_lfence();
                require(value==page_value(o.seed,i),"calibration read value mismatch");
            }
            std::cout<<"PROBE_MEASURED case=calibration"<<std::endl;
            wait_gate("SAVE");
            std::ifstream manifest(o.output/"offsets.txt");
            std::set<size_t> distinct;
            for(auto &page:order)
                require(bool(manifest>>page) && page<o.pages && distinct.insert(page).second,"invalid or duplicated manifest offset");
            std::string trailing;
            require(!(manifest>>trailing),"unexpected data in offsets file");
        } else {
            std::iota(order.begin(),order.end(),0);
        }
        for(const auto &run:runs(o)) {
            auto &buffer=run.dram?dram:target;
            for(size_t i=0;i<run.batches*workers;++i) buffer.flush(order[i]);
            _mm_mfence();
            std::vector<Batch> result(run.batches);
            std::cout<<"PROBE_READY case="<<run.id<<std::endl;
            wait_gate("GO");
            session.measure(run,buffer,order,result);
            std::cout<<"PROBE_MEASURED case="<<run.id<<std::endl;
            wait_gate("SAVE");
            write_samples(o,run,order,result);
        }
        std::cout<<"IVB_DONE"<<std::endl;
    } catch(const std::exception &error) {
        std::cerr<<error.what()<<std::endl;
        return 1;
    }
}
