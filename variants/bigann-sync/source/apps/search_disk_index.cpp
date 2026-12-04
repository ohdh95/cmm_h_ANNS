// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "common_includes.h"
#include <boost/program_options.hpp>

#include "cmmh_cell_protocol.h"
#include "cmmh_index_backing.h"
#include "cmmh_timing_policy.h"
#include "flash_index_runtime_config.h"
#include "index.h"
#include "disk_utils.h"
#include "math_utils.h"
#include "memory_mapper.h"
#include "monotonic_raw_clock.h"
#include "partition.h"
#include "pq_flash_index.h"
#include "raw_query_stats.h"
#include "timer.h"
#include "percentile_stats.h"
#include "program_options_utils.hpp"
#include "tsc_calibration.h"

#ifndef _WINDOWS
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "linux_aligned_file_reader.h"
#else
#ifdef USE_BING_INFRA
#include "bing_aligned_file_reader.h"
#else
#include "windows_aligned_file_reader.h"
#endif
#endif

#include <sys/prctl.h>
#include <cerrno>
#include <cstdlib>
#include <iomanip>
#include <set>

static inline void perf_off()
{
    if (prctl(PR_TASK_PERF_EVENTS_DISABLE) != 0)
    {
        diskann::cerr << "Warning: prctl(PR_TASK_PERF_EVENTS_DISABLE) failed. errno=" << errno << std::endl;
    }
}

static inline void perf_on()
{
    if (prctl(PR_TASK_PERF_EVENTS_ENABLE) != 0)
    {
        diskann::cerr << "Warning: prctl(PR_TASK_PERF_EVENTS_ENABLE) failed. errno=" << errno << std::endl;
    }
}

constexpr bool WARMUP_ENABLED = false;

#ifndef DISKANN_GIT_COMMIT
#define DISKANN_GIT_COMMIT "unknown"
#endif
#ifndef DISKANN_GIT_DIRTY
#define DISKANN_GIT_DIRTY -1
#endif
#ifndef DISKANN_COMPILER_ID
#define DISKANN_COMPILER_ID "unknown"
#endif
#ifndef DISKANN_COMPILER_VERSION
#define DISKANN_COMPILER_VERSION "unknown"
#endif

namespace po = boost::program_options;

void print_stats(std::string category, std::vector<float> percentiles, std::vector<float> results)
{
    diskann::cout << std::setw(20) << category << ": " << std::flush;
    for (uint32_t s = 0; s < percentiles.size(); s++)
    {
        diskann::cout << std::setw(8) << percentiles[s] << "%";
    }
    diskann::cout << std::endl;
    diskann::cout << std::setw(22) << " " << std::flush;
    for (uint32_t s = 0; s < percentiles.size(); s++)
    {
        diskann::cout << std::setw(9) << results[s];
    }
    diskann::cout << std::endl;
}

template <typename T, typename LabelT = uint32_t>
int search_disk_index(diskann::Metric &metric, const std::string &index_path_prefix, const std::string &disk_index_file,
                      const std::string &result_output_prefix, const std::string &query_file,
                      const std::string &gt_file, const std::string &query_ids_file, const uint32_t num_threads,
                      const uint32_t recall_at, const uint32_t beamwidth, const uint32_t num_nodes_to_cache,
                      const uint32_t search_io_limit, const std::vector<uint32_t> &Lvec,
                      const float fail_if_recall_below, const std::vector<std::string> &query_filters,
                      const diskann::FlashIndexRuntimeConfig &runtime_config, const std::string &cell_name,
                      const bool formal_plan, const diskann::TscCalibration &tsc_calibration, const bool wait_for_go,
                      const bool use_reorder_data = false)
{
    const bool raw_primary = diskann::monotonic_raw_is_primary(runtime_config.timing_policy);
    diskann::cout << "Search parameters: #threads: " << num_threads << ", ";
    if (beamwidth <= 0)
        diskann::cout << "beamwidth to be optimized for each L value" << std::flush;
    else
        diskann::cout << " beamwidth: " << beamwidth << std::flush;
    if (search_io_limit == std::numeric_limits<uint32_t>::max())
        diskann::cout << "." << std::endl;
    else
        diskann::cout << ", io_limit: " << search_io_limit << "." << std::endl;

    std::string warmup_query_file = index_path_prefix + "_sample_data.bin";

    // load query bin
    T *query = nullptr;
    uint32_t *gt_ids = nullptr;
    float *gt_dists = nullptr;
    size_t query_num = 0, query_dim = 0, query_aligned_dim = 0, gt_num = 0, gt_dim = 0;
    if (query_file.empty())
    {
        throw std::invalid_argument("CMM-H cell has no query file");
    }
    diskann::load_aligned_bin<T>(query_file, query, query_num, query_dim, query_aligned_dim);
    std::vector<uint32_t> original_query_ids = diskann::load_original_query_ids(query_ids_file, query_num);
    if (formal_plan)
    {
        if (query_num != 10000 || query_dim != 128)
            throw std::invalid_argument("Formal BigANN query geometry must be exactly 10000 x 128");
        diskann::require_original_query_id_permutation(original_query_ids, query_num);
    }

    bool filtered_search = false;
    if (!query_filters.empty())
    {
        filtered_search = true;
        if (query_filters.size() != 1 && query_filters.size() != query_num)
        {
            std::cout << "Error. Mismatch in number of queries and size of query "
                         "filters file"
                      << std::endl;
            return -1; // To return -1 or some other error handling?
        }
    }

    bool calc_recall_flag = false;
    const bool ground_truth_requested =
        !gt_file.empty() && gt_file != std::string("null") && gt_file != std::string("NULL");
    if (ground_truth_requested)
    {
        if (!file_exists(gt_file))
        {
            throw std::invalid_argument("Ground-truth file does not exist: " + gt_file);
        }
        diskann::load_truthset(gt_file, gt_ids, gt_dists, gt_num, gt_dim);
        if (gt_num != query_num)
        {
            throw std::invalid_argument("Mismatch in query and ground-truth row counts");
        }
        calc_recall_flag = true;
    }
    if (formal_plan && (!calc_recall_flag || gt_num != 10000 || gt_dim != 100))
        throw std::invalid_argument("Formal BigANN ground-truth geometry must be exactly 10000 x 100");

    omp_set_dynamic(0);
    omp_set_num_threads(num_threads);

    std::shared_ptr<AlignedFileReader> reader = nullptr;
    if (runtime_config.backend != diskann::FlashIndexBackend::CmmhSystemRam)
    {
#ifdef _WINDOWS
#ifndef USE_BING_INFRA
        reader.reset(new WindowsAlignedFileReader());
#else
        reader.reset(new diskann::BingAlignedFileReader());
#endif
#else
        reader.reset(new LinuxAlignedFileReader());
#endif
    }

    std::unique_ptr<diskann::PQFlashIndex<T, LabelT>> _pFlashIndex(
        new diskann::PQFlashIndex<T, LabelT>(reader, metric, runtime_config));

    const std::string pq_table_bin = index_path_prefix + "_pq_pivots.bin";
    const std::string pq_compressed_vectors = index_path_prefix + "_pq_compressed.bin";
    int res = _pFlashIndex->load_from_separate_paths(num_threads, disk_index_file.c_str(), pq_table_bin.c_str(),
                                                     pq_compressed_vectors.c_str());

    if (res != 0)
    {
        return res;
    }
    if (formal_plan && _pFlashIndex->get_num_points() != 360000000ULL)
        throw std::invalid_argument("Formal CMM-H disk/PQ index must contain exactly 360,000,000 nodes");

    if (runtime_config.backend == diskann::FlashIndexBackend::CmmhSystemRam)
    {
        if (num_nodes_to_cache != 0)
            throw std::invalid_argument("CMM-H direct path requires zero DiskANN node cache");
        if (!_pFlashIndex->cmmh_has_no_aligned_reader())
            throw std::logic_error("CMM-H source-FD gate failed: aligned reader or contexts remain");
        diskann::cout << "CMMH_NODE_CACHE skipped=1 nodes=0" << std::endl;
    }
    else
    {
        std::vector<uint32_t> node_list;
        diskann::cout << "Caching " << num_nodes_to_cache << " nodes around medoid(s)" << std::endl;
        _pFlashIndex->cache_bfs_levels(num_nodes_to_cache, node_list);
        _pFlashIndex->load_cache_list(node_list);
    }

    diskann::require_measurement_outputs_absent(result_output_prefix, Lvec, recall_at);
    if (runtime_config.backend == diskann::FlashIndexBackend::CmmhSystemRam)
    {
        diskann::cout << "CMMH_CELL_PROVENANCE"
                      << " cell=" << cell_name << " warmup=" << (WARMUP_ENABLED ? 1 : 0)
                      << " node_cache=" << num_nodes_to_cache << " query_rows=" << query_num
                      << " query_file=" << std::quoted(query_file)
                      << " gt_file=" << std::quoted(ground_truth_requested ? gt_file : std::string("<none>"))
                      << " query_ids_file="
                      << std::quoted(query_ids_file.empty() ? std::string("<row-index>") : query_ids_file)
                      << " raw_query_stats=no-overwrite" << std::endl;
        diskann::cout << "CMMH_SOURCE_FD_HOOK"
                      << " cell=" << cell_name << " fd_dir=/proc/" << static_cast<long long>(::getpid())
                      << "/fd forbidden_path=" << std::quoted(disk_index_file)
                      << " aligned_reader=absent reader_contexts=0 traversal=cmmh-direct" << std::endl;
        const char *omp_proc_bind = std::getenv("OMP_PROC_BIND");
        const char *omp_places = std::getenv("OMP_PLACES");
        diskann::cout << "OMP_PINNING_HOOK"
                      << " cell=" << cell_name << " threads=" << num_threads
                      << " omp_proc_bind=" << std::quoted(omp_proc_bind == nullptr ? "<unset>" : omp_proc_bind)
                      << " omp_places=" << std::quoted(omp_places == nullptr ? "<unset>" : omp_places)
                      << " omp_runtime_proc_bind=" << static_cast<int>(omp_get_proc_bind())
                      << " omp_num_places=" << omp_get_num_places() << " omp_dynamic=" << omp_get_dynamic()
                      << " task_status_glob="
                      << std::quoted("/proc/" + std::to_string(static_cast<long long>(::getpid())) + "/task/*/status")
                      << " required=controller-verify-thread-cpus" << std::endl;
        diskann::cout << "CMMH_HELPER_AFFINITY_HOOK"
                      << " cell=" << cell_name << " enabled=" << (runtime_config.helper_load.enabled ? 1 : 0)
                      << " search_threads=" << num_threads << " helper_workers=" << runtime_config.helper_load.workers
                      << " runnable_search_plus_helper=" << num_threads + runtime_config.helper_load.workers
                      << " policy=inherit-creator-cpu-mask automatic_pinning=0 worker_comm_prefix=cmmh-hlp-"
                      << " task_comm_glob="
                      << std::quoted("/proc/" + std::to_string(static_cast<long long>(::getpid())) + "/task/*/comm")
                      << " required=controller-pin-helper-away-from-search-or-mark-run-invalid" << std::endl;
        runtime_config.cmmh_backing->emit_verification_hooks(diskann::cout, cell_name);
        diskann::cmmh_ready_go_gate(cell_name, wait_for_go, std::cin, diskann::cout);
    }

    uint64_t warmup_L = 20;
    uint64_t warmup_num = 0, warmup_dim = 0, warmup_aligned_dim = 0;
    T *warmup = nullptr;

    if (WARMUP_ENABLED)
    {
        if (file_exists(warmup_query_file))
        {
            diskann::load_aligned_bin<T>(warmup_query_file, warmup, warmup_num, warmup_dim, warmup_aligned_dim);
        }
        else
        {
            warmup_num = (std::min)((uint32_t)150000, (uint32_t)15000 * num_threads);
            warmup_dim = query_dim;
            warmup_aligned_dim = query_aligned_dim;
            diskann::alloc_aligned(((void **)&warmup), warmup_num * warmup_aligned_dim * sizeof(T), 8 * sizeof(T));
            std::memset(warmup, 0, warmup_num * warmup_aligned_dim * sizeof(T));
            std::random_device rd;
            std::mt19937 gen(rd());
            std::uniform_int_distribution<> dis(-128, 127);
            for (uint32_t i = 0; i < warmup_num; i++)
            {
                for (uint32_t d = 0; d < warmup_dim; d++)
                {
                    warmup[i * warmup_aligned_dim + d] = (T)dis(gen);
                }
            }
        }
        diskann::cout << "Warming up index... " << std::flush;
        std::vector<uint64_t> warmup_result_ids_64(warmup_num, 0);
        std::vector<float> warmup_result_dists(warmup_num, 0);

#pragma omp parallel for schedule(dynamic, 1)
        for (int64_t i = 0; i < (int64_t)warmup_num; i++)
        {
            _pFlashIndex->cached_beam_search(warmup + (i * warmup_aligned_dim), 1, warmup_L,
                                             warmup_result_ids_64.data() + (i * 1),
                                             warmup_result_dists.data() + (i * 1), 4);
        }
        diskann::cout << "..done" << std::endl;
    }

    diskann::cout.setf(std::ios_base::fixed, std::ios_base::floatfield);
    diskann::cout.precision(2);

    std::string recall_string = "Recall@" + std::to_string(recall_at);
    diskann::cout << std::setw(6) << "L" << std::setw(12) << "Beamwidth" << std::setw(16) << "QPS" << std::setw(16)
                  << "Mean Lat (us)" << std::setw(16) << "99.9 Lat (us)" << std::setw(16) << "Mean IOs";
    if (!raw_primary)
    {
        diskann::cout << std::setw(16) << "Mean IO (us)" << std::setw(16) << "Mean CPU (us)" << std::setw(16)
                      << "Mean CPU1 (us)" << std::setw(16) << "Mean CPU2 (us)" << std::setw(16) << "Mean CPU3 (us)";
    }
    if (calc_recall_flag)
    {
        diskann::cout << std::setw(16) << recall_string << std::endl;
    }
    else
        diskann::cout << std::endl;
    diskann::cout << "=================================================================="
                     "================================================================="
                  << std::endl;

    struct RepeatedQueryPass
    {
        std::string query_file;
        std::string truth_file;
        std::string ids_file;
        std::string output_prefix;
        bool counters_at_windows;
    };
    std::vector<RepeatedQueryPass> ivce_passes;
    std::vector<uint32_t> pass_levels = Lvec;
    if (const char *schedule = std::getenv("DISKANN_IVCE_PASS_PLAN"))
    {
        if (!runtime_config.cmmh_backing || formal_plan || !wait_for_go || !raw_primary || !calc_recall_flag ||
            num_threads != 1 || beamwidth != 4 || Lvec.size() != 1 || Lvec.front() != 300 ||
            query_num % 200 != 0 || filtered_search || runtime_config.helper_load.enabled)
            throw std::invalid_argument("IV-E pass scheduling requires a parked, fixed T1/W4/L300 search");
        std::ifstream plan(schedule);
        if (!plan)
            throw std::invalid_argument("cannot read IV-E pass plan");
        for (std::string line; std::getline(plan, line);)
        {
            std::istringstream row(line);
            RepeatedQueryPass pass{};
            int windowed;
            std::string extra;
            if (!(row >> pass.query_file >> pass.truth_file >> pass.ids_file >> pass.output_prefix >> windowed) ||
                (windowed != 0 && windowed != 1) || (row >> extra))
                throw std::invalid_argument("invalid IV-E pass row");
            pass.counters_at_windows = windowed == 1;
            diskann::require_measurement_outputs_absent(pass.output_prefix, Lvec, recall_at);
            ivce_passes.push_back(pass);
        }
        if (ivce_passes.empty())
            throw std::invalid_argument("empty IV-E pass plan");
        pass_levels.assign(ivce_passes.size(), Lvec.front());
    }

    std::vector<std::vector<uint32_t>> query_result_ids(pass_levels.size());
    std::vector<std::vector<float>> query_result_dists(pass_levels.size());

    uint32_t optimized_beamwidth = 2;

    double best_recall = 0.0;

    for (uint32_t test_id = 0; test_id < pass_levels.size(); test_id++)
    {
        uint32_t L = pass_levels[test_id];
        const auto *pass = ivce_passes.empty() ? nullptr : &ivce_passes[test_id];
        const auto &pass_prefix = pass ? pass->output_prefix : result_output_prefix;
        if (pass)
        {
            const auto expected_rows = query_num;
            const auto expected_dim = query_dim;
            diskann::aligned_free(query);
            query = nullptr;
            diskann::load_aligned_bin<T>(pass->query_file, query, query_num, query_dim, query_aligned_dim);
            delete[] gt_ids;
            delete[] gt_dists;
            gt_ids = nullptr;
            gt_dists = nullptr;
            diskann::load_truthset(pass->truth_file, gt_ids, gt_dists, gt_num, gt_dim);
            if (gt_num != expected_rows || query_num != expected_rows || query_dim != expected_dim)
                throw std::invalid_argument("IV-E query/ground-truth geometry changed between passes");
            original_query_ids = diskann::load_original_query_ids(pass->ids_file, query_num);
            diskann::require_original_query_id_permutation(original_query_ids, query_num);
            diskann::cout << "IVCE_PASS index=" << test_id << " windowed=" << pass->counters_at_windows << std::endl;
        }

        if (L < recall_at)
        {
            diskann::cout << "Ignoring search with L:" << L << " since it's smaller than K:" << recall_at << std::endl;
            continue;
        }

        if (beamwidth <= 0)
        {
            diskann::cout << "Tuning beamwidth.." << std::endl;
            optimized_beamwidth =
                optimize_beamwidth(_pFlashIndex, warmup, warmup_num, warmup_aligned_dim, L, optimized_beamwidth);
        }
        else
            optimized_beamwidth = beamwidth;

        query_result_ids[test_id].resize(recall_at * query_num);
        query_result_dists[test_id].resize(recall_at * query_num);

        auto stats = std::make_unique<diskann::QueryStats[]>(query_num);

        std::vector<uint64_t> query_result_ids_64(recall_at * query_num);
        if (formal_plan || (runtime_config.cmmh_backing && wait_for_go))
            diskann::cmmh_l_ready_go_gate(cell_name, L, wait_for_go, std::cin, diskann::cout);
        _pFlashIndex->cmmh_helper_wait_idle();
        _pFlashIndex->cmmh_helper_reset_metrics();
        perf_on();
        std::chrono::steady_clock::time_point steady_batch_start;
        uint64_t raw_batch_start_ns = 0;
        if (raw_primary)
        {
            const int clock_error = diskann::read_monotonic_raw_ns(raw_batch_start_ns);
            if (clock_error != 0)
                throw std::runtime_error("CLOCK_MONOTONIC_RAW batch-start failure, errno=" +
                                         std::to_string(clock_error));
        }
        else
        {
            steady_batch_start = std::chrono::steady_clock::now();
        }

        auto search_one_query = [&](int64_t i) {
            if (!filtered_search)
            {
                _pFlashIndex->cached_beam_search(query + (i * query_aligned_dim), recall_at, L,
                                                 query_result_ids_64.data() + (i * recall_at),
                                                 query_result_dists[test_id].data() + (i * recall_at),
                                                 optimized_beamwidth, use_reorder_data, stats.get() + i);
            }
            else
            {
                LabelT label_for_search;
                if (query_filters.size() == 1)
                { // one label for all queries
                    label_for_search = _pFlashIndex->get_converted_label(query_filters[0]);
                }
                else
                { // one label for each query
                    label_for_search = _pFlashIndex->get_converted_label(query_filters[i]);
                }
                _pFlashIndex->cached_beam_search(
                    query + (i * query_aligned_dim), recall_at, L, query_result_ids_64.data() + (i * recall_at),
                    query_result_dists[test_id].data() + (i * recall_at), optimized_beamwidth, true, label_for_search,
                    use_reorder_data, stats.get() + i);
            }
        };
        if (pass && pass->counters_at_windows)
        {
            for (size_t i = 0; i < query_num; ++i)
            {
                search_one_query(static_cast<int64_t>(i));
                const size_t completed = i + 1;
                if (completed % 200 == 0)
                {
                    diskann::cout << "IVCE_WINDOW cell=" << cell_name << " l=" << L
                                  << " completed=" << completed << std::endl;
                    std::string token;
                    const std::string expected = "ACK_WINDOW " + cell_name + " " + std::to_string(L) + " " +
                                                 std::to_string(completed);
                    if (!std::getline(std::cin, token) || token != expected)
                        throw std::runtime_error("IV-E window was not acknowledged");
                }
            }
        }
        else
        {
#pragma omp parallel for schedule(dynamic, 1)
            for (int64_t i = 0; i < static_cast<int64_t>(query_num); ++i)
                search_one_query(i);
        }
        // Include tail helper work in batch latency/QPS and prevent helper
        // loads from crossing the controller's per-L cache/counter barrier.
        _pFlashIndex->cmmh_helper_wait_idle();
        uint64_t raw_batch_end_ns = 0;
        std::chrono::steady_clock::time_point steady_batch_end;
        if (raw_primary)
        {
            const int clock_error = diskann::read_monotonic_raw_ns(raw_batch_end_ns);
            if (clock_error != 0 || raw_batch_end_ns <= raw_batch_start_ns)
                throw std::runtime_error("CLOCK_MONOTONIC_RAW batch-end failure, errno=" +
                                         std::to_string(clock_error == 0 ? ERANGE : clock_error));
        }
        else
        {
            steady_batch_end = std::chrono::steady_clock::now();
        }
        perf_off();

        const diskann::CmmhHelperLoadMetrics helper_metrics = _pFlashIndex->cmmh_helper_metrics();
        if (runtime_config.helper_load.enabled)
        {
            const uint64_t classified = helper_metrics.enqueued + helper_metrics.deduplicated +
                                        helper_metrics.queue_full + helper_metrics.enqueue_failures +
                                        helper_metrics.rejected_stopping;
            if (classified != helper_metrics.submitted || helper_metrics.processed != helper_metrics.enqueued ||
                helper_metrics.bytes_touched !=
                    helper_metrics.processed * diskann::CmmhHelperLoadPrefetcher::LOAD_BYTES ||
                helper_metrics.enqueue_failures != 0)
            {
                throw std::logic_error("CMM-H helper-load metric conservation failure");
            }
        }
        diskann::cout << "CMMH_HELPER_LOAD_METRICS"
                      << " cell=" << cell_name << " l=" << L
                      << " enabled=" << (runtime_config.helper_load.enabled ? 1 : 0)
                      << " workers=" << runtime_config.helper_load.workers
                      << " queue_depth=" << runtime_config.helper_load.queue_depth
                      << " lookahead=" << runtime_config.helper_load.lookahead
                      << " page_bytes=" << diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES
                      << " load_bytes=" << diskann::CmmhHelperLoadPrefetcher::LOAD_BYTES
                      << " submitted=" << helper_metrics.submitted << " enqueued=" << helper_metrics.enqueued
                      << " deduplicated=" << helper_metrics.deduplicated << " queue_full=" << helper_metrics.queue_full
                      << " enqueue_failures=" << helper_metrics.enqueue_failures
                      << " rejected_stopping=" << helper_metrics.rejected_stopping
                      << " processed=" << helper_metrics.processed << " bytes_touched=" << helper_metrics.bytes_touched
                      << " queue_high_watermark=" << helper_metrics.queue_high_watermark
                      << " active_workers_peak=" << helper_metrics.active_workers_peak
                      << " tail_drain=included-in-batch" << std::endl;

        if (raw_primary)
        {
            for (size_t row = 0; row < query_num; ++row)
            {
                const auto &value = stats[row];
                if (value.clock_error != 0 || value.monotonic_raw_start_ns == 0 ||
                    value.monotonic_raw_end_ns <= value.monotonic_raw_start_ns || value.total_latency_ns == 0)
                {
                    throw std::runtime_error("CLOCK_MONOTONIC_RAW per-query timing failure at row " +
                                             std::to_string(row) + ", errno=" +
                                             std::to_string(value.clock_error));
                }
                if (value.tsc_migrated != 0 || value.tsc_aux_start != value.tsc_aux_end || value.total_cycle == 0)
                    throw std::runtime_error("diagnostic RDTSCP within-query AUX check failed at row " +
                                             std::to_string(row));
            }
        }

        const uint64_t raw_batch_elapsed_ns =
            raw_primary ? raw_batch_end_ns - raw_batch_start_ns : 0;
        const std::chrono::duration<double> steady_diff = steady_batch_end - steady_batch_start;
        const double qps = raw_primary ? static_cast<double>(query_num) * 1.0e9 /
                                             static_cast<double>(raw_batch_elapsed_ns)
                                       : static_cast<double>(query_num) / steady_diff.count();
        if (raw_primary)
        {
            diskann::cout << "MONOTONIC_BATCH_TIMING"
                          << " cell=" << cell_name << " l=" << L << " clock=CLOCK_MONOTONIC_RAW"
                          << " start_ns=" << raw_batch_start_ns << " end_ns=" << raw_batch_end_ns
                          << " elapsed_ns=" << raw_batch_elapsed_ns << " rows=" << query_num
                          << " qps=" << std::setprecision(17) << qps << std::setprecision(2) << std::endl;
        }
        const double cycles_per_us = raw_primary ? 0.0 : tsc_calibration.cycles_per_microsecond();

        diskann::convert_types<uint64_t, uint32_t>(query_result_ids_64.data(), query_result_ids[test_id].data(),
                                                   query_num, recall_at);

        const double mean_latency_us =
            raw_primary
                ? diskann::get_mean_stats<uint64_t>(
                      stats.get(), query_num, [](const diskann::QueryStats &value) { return value.total_latency_ns; }) /
                      1000.0
                : diskann::get_mean_stats<unsigned long long>(
                      stats.get(), query_num, [](const diskann::QueryStats &value) { return value.total_cycle; }) /
                      cycles_per_us;

        const double latency_999_us =
            raw_primary ? static_cast<double>(diskann::get_percentile_stats<uint64_t>(
                              stats.get(), query_num, 0.999,
                              [](const diskann::QueryStats &value) { return value.total_latency_ns; })) /
                              1000.0
                        : static_cast<double>(diskann::get_percentile_stats<unsigned long long>(
                              stats.get(), query_num, 0.999,
                              [](const diskann::QueryStats &value) { return value.total_cycle; })) /
                              cycles_per_us;

        auto mean_ios = diskann::get_mean_stats<uint32_t>(stats.get(), query_num,
                                                          [](const diskann::QueryStats &stats) { return stats.n_ios; });

        const double mean_cpu_cycles =
            raw_primary ? 0.0
                        : diskann::get_mean_stats<unsigned long long>(
                              stats.get(), query_num, [](const diskann::QueryStats &value) { return value.cpu_cycle; });
        const double mean_cpu1_cycles =
            raw_primary
                ? 0.0
                : diskann::get_mean_stats<unsigned long long>(
                      stats.get(), query_num, [](const diskann::QueryStats &value) { return value.cpu_cycle1; });
        const double mean_cpu2_cycles =
            raw_primary
                ? 0.0
                : diskann::get_mean_stats<unsigned long long>(
                      stats.get(), query_num, [](const diskann::QueryStats &value) { return value.cpu_cycle2; });
        const double mean_cpu3_cycles =
            raw_primary
                ? 0.0
                : diskann::get_mean_stats<unsigned long long>(
                      stats.get(), query_num, [](const diskann::QueryStats &value) { return value.cpu_cycle3; });
        const double mean_io_cycles =
            raw_primary ? 0.0
                        : diskann::get_mean_stats<unsigned long long>(
                              stats.get(), query_num, [](const diskann::QueryStats &value) { return value.io_cycle; });

        auto get_zero_copy_totals = [&](uint32_t cpu_stage, size_t order_bucket) {
            unsigned long long total_cycles = 0;
            unsigned long long total_count = 0;
            for (uint64_t i = 0; i < query_num; i++)
            {
                const auto &cur = stats[i];
                const unsigned long long *cycles = nullptr;
                const unsigned long long *counts = nullptr;

                if (cpu_stage == 1)
                {
                    cycles = cur.zero_copy_cpu1_iter_cycle;
                    counts = cur.zero_copy_cpu1_iter_count;
                }
                else if (cpu_stage == 2)
                {
                    cycles = cur.zero_copy_cpu2_iter_cycle;
                    counts = cur.zero_copy_cpu2_iter_count;
                }
                else
                {
                    cycles = cur.zero_copy_cpu3_iter_cycle;
                    counts = cur.zero_copy_cpu3_iter_count;
                }
                total_cycles += cycles[order_bucket];
                total_count += counts[order_bucket];
            }
            return std::make_pair(total_cycles, total_count);
        };

        auto to_us = [&](const std::pair<unsigned long long, unsigned long long> &v) {
            if (query_num == 0)
                return 0.0;
            return static_cast<double>(v.first) / static_cast<double>(query_num) / cycles_per_us;
        };

        auto print_zero_copy_stage = [&](uint32_t cpu_stage, const std::string &stage_name) {
            const auto iter1 = get_zero_copy_totals(cpu_stage, 0);
            const auto iter2 = get_zero_copy_totals(cpu_stage, 1);
            const auto iter3 = get_zero_copy_totals(cpu_stage, 2);
            const auto iter4 = get_zero_copy_totals(cpu_stage, 3);
            const auto iter5p = get_zero_copy_totals(cpu_stage, 4);
            const auto total_cycles = iter1.first + iter2.first + iter3.first + iter4.first + iter5p.first;
            if (total_cycles == 0)
                return;

            if (raw_primary)
            {
                diskann::cout << "ZERO_COPY_DIAGNOSTIC_CYCLES"
                              << " cell=" << cell_name << " l=" << L << " stage=" << stage_name
                              << " iter1_cycles=" << iter1.first << " iter1_count=" << iter1.second
                              << " iter2_cycles=" << iter2.first << " iter2_count=" << iter2.second
                              << " iter3_cycles=" << iter3.first << " iter3_count=" << iter3.second
                              << " iter4_cycles=" << iter4.first << " iter4_count=" << iter4.second
                              << " iter5plus_cycles=" << iter5p.first << " iter5plus_count=" << iter5p.second
                              << " conversion=forbidden" << std::endl;
            }
            else
            {
                diskann::cout << stage_name << " per-order latency (us): "
                              << "1st=" << to_us(iter1) << ", "
                              << "2nd=" << to_us(iter2) << ", "
                              << "3rd=" << to_us(iter3) << ", "
                              << "4th=" << to_us(iter4) << ", "
                              << "5th+=" << to_us(iter5p) << std::endl;
            }
        };

        double recall = 0;
        if (calc_recall_flag)
        {
            recall = diskann::calculate_recall((uint32_t)query_num, gt_ids, gt_dists, (uint32_t)gt_dim,
                                               query_result_ids[test_id].data(), recall_at, recall_at);
            best_recall = std::max(recall, best_recall);
        }

        diskann::cout << std::setw(6) << L << std::setw(12) << optimized_beamwidth << std::setw(16) << qps
                      << std::setw(16) << mean_latency_us << std::setw(16) << latency_999_us << std::setw(16)
                      << mean_ios;
        if (!raw_primary)
        {
            diskann::cout << std::setw(16) << mean_io_cycles / cycles_per_us << std::setw(16)
                          << mean_cpu_cycles / cycles_per_us << std::setw(16) << mean_cpu1_cycles / cycles_per_us
                          << std::setw(16) << mean_cpu2_cycles / cycles_per_us << std::setw(16)
                          << mean_cpu3_cycles / cycles_per_us;
        }
        if (calc_recall_flag)
        {
            diskann::cout << std::setw(16) << recall << std::endl;
        }
        else
            diskann::cout << std::endl;

        print_zero_copy_stage(1, "CPU1");
        print_zero_copy_stage(2, "CPU2");
        print_zero_copy_stage(3, "CPU3");
        const std::string raw_stats_file = diskann::raw_query_stats_path(pass_prefix, L);
        diskann::write_raw_query_stats_csv(raw_stats_file, cell_name, L, stats.get(), query_num, original_query_ids,
                                           tsc_calibration, runtime_config.timing_policy);
        diskann::cout << "RAW_QUERY_STATS"
                      << " cell=" << cell_name << " l=" << L << " rows=" << query_num
                      << " path=" << std::quoted(raw_stats_file);
        if (raw_primary)
        {
            diskann::cout << " schema=cmmh-query-stats/v3 primary_clock=CLOCK_MONOTONIC_RAW"
                          << " diagnostic_tsc_hz=" << std::setprecision(17) << tsc_calibration.hz;
        }
        else
        {
            // Preserve the frozen v2 marker consumed by the EXP-21 controller.
            diskann::cout << " tsc_hz=" << std::setprecision(17) << tsc_calibration.hz;
        }
        diskann::cout << std::setprecision(2) << std::endl;
        diskann::write_query_result_bins_no_replace(pass_prefix, L, query_result_ids[test_id].data(),
                                                    query_result_dists[test_id].data(), query_num, recall_at);
        diskann::cout << "QUERY_RESULT_BINS"
                      << " cell=" << cell_name << " l=" << L << " rows=" << query_num << " dimensions=" << recall_at
                      << " ids_path=" << std::quoted(diskann::query_result_ids_path(pass_prefix, L))
                      << " dists_path=" << std::quoted(diskann::query_result_dists_path(pass_prefix, L))
                      << " publication=no-overwrite" << std::endl;
        if (formal_plan || (runtime_config.cmmh_backing && wait_for_go))
            diskann::cmmh_l_measured_ack_gate(cell_name, L, wait_for_go, std::cin, diskann::cout);
    }

    diskann::aligned_free(query);
    delete[] gt_ids;
    delete[] gt_dists;
    if (warmup != nullptr)
        diskann::aligned_free(warmup);
    return best_recall >= fail_if_recall_below ? 0 : -1;
}

int main(int argc, char **argv)
{
    perf_off();              // 시작하자마자 카운트 OFF
    std::string data_type, dist_fn, index_path_prefix, result_path_prefix, query_file, gt_file, query_ids_file,
        filter_label, label_type, query_filters_file, storage_backend, disk_index_file, layout_map_file, cmmh_cell_plan,
        cmmh_timing_policy_name = diskann::CPUID_INVARIANT_TSC_V1;
    uint32_t num_threads, K, W, num_nodes_to_cache, search_io_limit;
    uint32_t cmmh_start_ordinal = 0;
    int cmmh_numa_node = -1;
    uint64_t cmmh_allocation_bytes = 0;
    std::vector<uint32_t> Lvec;
    bool use_reorder_data = false;
    bool cmmh_zero_copy = true;
    bool cmmh_cpu_prefetch = false;
    bool cmmh_helper_load = false;
    bool cmmh_helper_pair_smoke = false;
    bool cmmh_helper_paired_formal = false;
    bool cmmh_helper_block0_formal = false;
    uint32_t cmmh_helper_workers = 0;
    uint32_t cmmh_helper_queue_depth = 0;
    uint32_t cmmh_helper_lookahead = 0;
    bool cmmh_wait_for_go = false;
    bool query_file_supplied = false;
    bool gt_file_supplied = false;
    bool query_ids_file_supplied = false;
    bool node_cache_control_supplied = false;
    bool zero_copy_control_supplied = false;
    bool cpu_prefetch_control_supplied = false;
    bool helper_load_control_supplied = false;
    bool helper_workers_control_supplied = false;
    bool helper_queue_depth_control_supplied = false;
    bool helper_lookahead_control_supplied = false;
    bool timing_policy_control_supplied = false;
    bool start_ordinal_control_supplied = false;
    float fail_if_recall_below = 0.0f;

    po::options_description desc{
        program_options_utils::make_program_description("search_disk_index", "Searches on-disk DiskANN indexes")};
    try
    {
        desc.add_options()("help,h", "Print information on arguments");

        // Required parameters
        po::options_description required_configs("Required");
        required_configs.add_options()("data_type", po::value<std::string>(&data_type)->required(),
                                       program_options_utils::DATA_TYPE_DESCRIPTION);
        required_configs.add_options()("dist_fn", po::value<std::string>(&dist_fn)->required(),
                                       program_options_utils::DISTANCE_FUNCTION_DESCRIPTION);
        required_configs.add_options()("storage_backend", po::value<std::string>(&storage_backend)->required(),
                                       "Required explicit backend: ssd or cmmh");
        required_configs.add_options()("index_path_prefix", po::value<std::string>(&index_path_prefix),
                                       program_options_utils::INDEX_PATH_PREFIX_DESCRIPTION);
        required_configs.add_options()("result_path", po::value<std::string>(&result_path_prefix),
                                       program_options_utils::RESULT_PATH_DESCRIPTION);
        required_configs.add_options()("recall_at,K", po::value<uint32_t>(&K)->required(),
                                       program_options_utils::NUMBER_OF_RESULTS_DESCRIPTION);
        required_configs.add_options()("search_list,L",
                                       po::value<std::vector<uint32_t>>(&Lvec)->multitoken()->required(),
                                       program_options_utils::SEARCH_LIST_DESCRIPTION);

        // Optional parameters
        po::options_description optional_configs("Optional");
        optional_configs.add_options()("query_file", po::value<std::string>(&query_file),
                                       "Global query file for single-cell mode; formal V2 stores it per cell");
        optional_configs.add_options()("gt_file", po::value<std::string>(&gt_file)->default_value(std::string("null")),
                                       program_options_utils::GROUND_TRUTH_FILE_DESCRIPTION);
        optional_configs.add_options()("query_ids_file", po::value<std::string>(&query_ids_file),
                                       "Packed little-endian u32 original-query IDs; row index if omitted");
        optional_configs.add_options()("beamwidth,W", po::value<uint32_t>(&W)->default_value(2),
                                       program_options_utils::BEAMWIDTH);
        optional_configs.add_options()("num_nodes_to_cache", po::value<uint32_t>(&num_nodes_to_cache)->default_value(0),
                                       program_options_utils::NUMBER_OF_NODES_TO_CACHE);
        optional_configs.add_options()(
            "search_io_limit",
            po::value<uint32_t>(&search_io_limit)->default_value(std::numeric_limits<uint32_t>::max()),
            "Max #IOs for search.  Default value: uint32::max()");
        optional_configs.add_options()("num_threads,T",
                                       po::value<uint32_t>(&num_threads)->default_value(omp_get_num_procs()),
                                       program_options_utils::NUMBER_THREADS_DESCRIPTION);
        optional_configs.add_options()("use_reorder_data", po::bool_switch()->default_value(false),
                                       "Include full precision data in the index. Use only in "
                                       "conjuction with compressed data on SSD.  Default value: false");
        optional_configs.add_options()("filter_label",
                                       po::value<std::string>(&filter_label)->default_value(std::string("")),
                                       program_options_utils::FILTER_LABEL_DESCRIPTION);
        optional_configs.add_options()("query_filters_file",
                                       po::value<std::string>(&query_filters_file)->default_value(std::string("")),
                                       program_options_utils::FILTERS_FILE_DESCRIPTION);
        optional_configs.add_options()("label_type", po::value<std::string>(&label_type)->default_value("uint"),
                                       program_options_utils::LABEL_TYPE_DESCRIPTION);
        optional_configs.add_options()("fail_if_recall_below",
                                       po::value<float>(&fail_if_recall_below)->default_value(0.0f),
                                       program_options_utils::FAIL_IF_RECALL_BELOW);
        optional_configs.add_options()("disk_index_file",
                                       po::value<std::string>(&disk_index_file)->default_value(std::string("")),
                                       "Disk-index file; defaults to <index_path_prefix>_disk.index");
        optional_configs.add_options()("layout_map_file",
                                       po::value<std::string>(&layout_map_file)->default_value(std::string("")),
                                       "EXP-20 partition/map for a relaid file; empty means identity");
        optional_configs.add_options()(
            "cmmh_cell_plan", po::value<std::string>(&cmmh_cell_plan)->default_value(std::string("")),
            "Strict formal CMMH_CELL_PLAN_V2 file: EXP-28/30 has 6 base cells; EXP-31 Block-0 has 3");
        optional_configs.add_options()(
            "cmmh_start_ordinal", po::value<uint32_t>(&cmmh_start_ordinal)->default_value(0),
            "Formal CMM-H one-shot start ordinal (must be 0)");
        optional_configs.add_options()("cmmh_numa_node", po::value<int>(&cmmh_numa_node)->default_value(-1),
                                       "Required guest CMM-H system-ram NUMA node (expected 1; never inferred)");
        optional_configs.add_options()("cmmh_allocation_bytes",
                                       po::value<uint64_t>(&cmmh_allocation_bytes)->default_value(0),
                                       "Required one-time persistent CMM-H allocation size in bytes");
        optional_configs.add_options()("cmmh_zero_copy",
                                       po::value<bool>(&cmmh_zero_copy)->default_value(true),
                                       "Read node records in place (baseline: true)");
        optional_configs.add_options()("cmmh_cpu_prefetch",
                                       po::value<bool>(&cmmh_cpu_prefetch)->default_value(false),
                                       "Issue __builtin_prefetch for CMM-H nodes (baseline: false)");
        optional_configs.add_options()(
            "cmmh_helper_load", po::value<bool>(&cmmh_helper_load)->default_value(false),
            "Use explicit background volatile-load prefetch workers for CMM-H (must be explicit in formal runs)");
        optional_configs.add_options()(
            "cmmh_helper_pair_smoke", po::bool_switch(&cmmh_helper_pair_smoke)->default_value(false),
            "EXP-30 only: stage once, then run helper-off and helper-on cells in one process");
        optional_configs.add_options()(
            "cmmh_helper_paired_formal", po::bool_switch(&cmmh_helper_paired_formal)->default_value(false),
            "EXP-30 only: expand each validated EXP-28 cell to a retained-stage helper OFF/ON pair");
        optional_configs.add_options()(
            "cmmh_helper_block0_formal", po::bool_switch(&cmmh_helper_block0_formal)->default_value(false),
            "EXP-31 only: expand exactly three Block-0 layouts to retained-stage helper OFF/ON pairs");
        optional_configs.add_options()("cmmh_helper_workers",
                                       po::value<uint32_t>(&cmmh_helper_workers)->default_value(0),
                                       "Number of CMM-H helper-load worker threads; 0 iff helper-load is disabled");
        optional_configs.add_options()(
            "cmmh_helper_queue_depth", po::value<uint32_t>(&cmmh_helper_queue_depth)->default_value(0),
            "Global bounded CMM-H helper-load queue capacity; 0 iff helper-load is disabled");
        optional_configs.add_options()(
            "cmmh_helper_lookahead", po::value<uint32_t>(&cmmh_helper_lookahead)->default_value(0),
            "Maximum upcoming frontier node pages submitted per beam iteration; 0 iff helper-load is disabled");
        optional_configs.add_options()("cmmh_wait_for_go", po::bool_switch(&cmmh_wait_for_go)->default_value(false),
                                       "Stop at READY after each stage and require exact GO <cell> on stdin");
        optional_configs.add_options()(
            "cmmh_timing_policy",
            po::value<std::string>(&cmmh_timing_policy_name)->default_value(diskann::CPUID_INVARIANT_TSC_V1),
            "CMM-H primary timing policy: cpuid-invariant-tsc-v1 or clock-monotonic-raw-primary-v1");

        // Merge required and optional parameters
        desc.add(required_configs).add(optional_configs);

        po::variables_map vm;
        po::store(po::parse_command_line(argc, argv, desc), vm);
        if (vm.count("help"))
        {
            std::cout << desc;
            return 0;
        }
        po::notify(vm);
        query_file_supplied = vm.count("query_file") != 0;
        gt_file_supplied = vm.count("gt_file") != 0 && !vm["gt_file"].defaulted();
        query_ids_file_supplied = vm.count("query_ids_file") != 0;
        node_cache_control_supplied = vm.count("num_nodes_to_cache") != 0 && !vm["num_nodes_to_cache"].defaulted();
        zero_copy_control_supplied = vm.count("cmmh_zero_copy") != 0 && !vm["cmmh_zero_copy"].defaulted();
        cpu_prefetch_control_supplied = vm.count("cmmh_cpu_prefetch") != 0 && !vm["cmmh_cpu_prefetch"].defaulted();
        helper_load_control_supplied = vm.count("cmmh_helper_load") != 0 && !vm["cmmh_helper_load"].defaulted();
        helper_workers_control_supplied =
            vm.count("cmmh_helper_workers") != 0 && !vm["cmmh_helper_workers"].defaulted();
        helper_queue_depth_control_supplied =
            vm.count("cmmh_helper_queue_depth") != 0 && !vm["cmmh_helper_queue_depth"].defaulted();
        helper_lookahead_control_supplied =
            vm.count("cmmh_helper_lookahead") != 0 && !vm["cmmh_helper_lookahead"].defaulted();
        timing_policy_control_supplied =
            vm.count("cmmh_timing_policy") != 0 && !vm["cmmh_timing_policy"].defaulted();
        start_ordinal_control_supplied =
            vm.count("cmmh_start_ordinal") != 0 && !vm["cmmh_start_ordinal"].defaulted();
        if (vm["use_reorder_data"].as<bool>())
            use_reorder_data = true;
    }
    catch (const std::exception &ex)
    {
        std::cerr << ex.what() << '\n';
        return -1;
    }

    diskann::Metric metric;
    if (dist_fn == std::string("mips"))
    {
        metric = diskann::Metric::INNER_PRODUCT;
    }
    else if (dist_fn == std::string("l2"))
    {
        metric = diskann::Metric::L2;
    }
    else if (dist_fn == std::string("cosine"))
    {
        metric = diskann::Metric::COSINE;
    }
    else
    {
        std::cout << "Unsupported distance function. Currently only L2/ Inner "
                     "Product/Cosine are supported."
                  << std::endl;
        return -1;
    }

    if ((data_type != std::string("float")) && (metric == diskann::Metric::INNER_PRODUCT))
    {
        std::cout << "Currently support only floating point data for Inner Product." << std::endl;
        return -1;
    }

    // A formal CMM-H plan has a stricter MAIN-01 rejection below. Preserve the
    // existing type guard for SSD and configurable single-cell runs.
    if (use_reorder_data && data_type != std::string("float") && cmmh_cell_plan.empty())
    {
        std::cout << "Error: Reorder data for reordering currently only "
                     "supported for float data type."
                  << std::endl;
        return -1;
    }

    if (filter_label != "" && query_filters_file != "")
    {
        std::cerr << "Only one of filter_label and query_filters_file should be provided" << std::endl;
        return -1;
    }

    std::vector<std::string> query_filters;
    if (filter_label != "")
    {
        query_filters.push_back(filter_label);
    }
    else if (query_filters_file != "")
    {
        query_filters = read_file_to_vector_of_strings(query_filters_file);
    }

    if (data_type != "float" && data_type != "int8" && data_type != "uint8")
    {
        std::cerr << "Unsupported data type. Use float or int8 or uint8" << std::endl;
        return -1;
    }

    try
    {
#ifdef DISKANN_CMMH_SYSTEM_RAM
        const std::string compiled_backend = "cmmh";
#else
        const std::string compiled_backend = "ssd";
#endif
        if (storage_backend != compiled_backend)
        {
            throw std::invalid_argument("requested --storage_backend=" + storage_backend +
                                        " but this binary was compiled for " + compiled_backend);
        }
        if (storage_backend != "ssd" && storage_backend != "cmmh")
        {
            throw std::invalid_argument("--storage_backend must be exactly ssd or cmmh");
        }
        const diskann::CmmhTimingPolicy cmmh_timing_policy =
            diskann::parse_cmmh_timing_policy(cmmh_timing_policy_name);
        const diskann::CmmhHelperLoadConfig cmmh_helper_config{cmmh_helper_load, cmmh_helper_workers,
                                                               cmmh_helper_queue_depth, cmmh_helper_lookahead};
        diskann::validate_cmmh_helper_load_config(cmmh_helper_config);
        if (cmmh_helper_config.enabled && cmmh_helper_config.lookahead > W)
            throw std::invalid_argument("--cmmh_helper_lookahead must be <= --beamwidth");
        const uint32_t helper_pair_mode_count = static_cast<uint32_t>(cmmh_helper_pair_smoke) +
                                                static_cast<uint32_t>(cmmh_helper_paired_formal) +
                                                static_cast<uint32_t>(cmmh_helper_block0_formal);
        if (helper_pair_mode_count > 1)
            throw std::invalid_argument("--cmmh_helper_pair_smoke, --cmmh_helper_paired_formal, and "
                                        "--cmmh_helper_block0_formal are mutually exclusive");

        std::vector<diskann::CmmhCell> cells;
        size_t base_cell_count = 0;
        bool plan_has_per_cell_queries = false;
        diskann::CmmhActiveCellRange active_cells{0, 1};
        if (!cmmh_cell_plan.empty())
        {
            if (storage_backend != "cmmh")
            {
                throw std::invalid_argument("--cmmh_cell_plan requires --storage_backend=cmmh");
            }
            if (!index_path_prefix.empty() || !result_path_prefix.empty() || !disk_index_file.empty() ||
                !layout_map_file.empty())
            {
                throw std::invalid_argument(
                    "--cmmh_cell_plan cannot be combined with single-cell index/result/disk/layout arguments");
            }
            cells = diskann::load_cmmh_cell_plan(cmmh_cell_plan);
            base_cell_count = cells.size();
            plan_has_per_cell_queries = !cells.front().query_file.empty();
            for (const auto &cell : cells)
            {
                if ((!cell.query_file.empty()) != plan_has_per_cell_queries)
                {
                    throw std::invalid_argument("CMM-H cell plan mixes V1 and V2 query fields");
                }
            }
            if (plan_has_per_cell_queries)
            {
                if (query_file_supplied || gt_file_supplied || query_ids_file_supplied)
                {
                    throw std::invalid_argument(
                        "CMMH_CELL_PLAN_V2 cannot be combined with global query/ground-truth/query-ID arguments");
                }
                if (cmmh_helper_pair_smoke)
                    throw std::invalid_argument(
                        "--cmmh_helper_pair_smoke is valid only for single-cell functionality tests");
                if (cmmh_helper_block0_formal)
                {
                    diskann::validate_formal_cmmh_block0_cell_plan(cells);
                    active_cells =
                        diskann::validate_formal_cmmh_block0_start_ordinal(cmmh_start_ordinal, cells.size());
                    if (!cmmh_helper_config.enabled)
                        throw std::invalid_argument(
                            "--cmmh_helper_block0_formal requires an enabled helper configuration");
                    cells = diskann::make_cmmh_helper_block0_formal_cells(cells);
                    active_cells = diskann::CmmhActiveCellRange{0, cells.size()};
                }
                else
                {
                    diskann::validate_formal_cmmh_cell_plan(cells);
                    active_cells = diskann::validate_formal_cmmh_start_ordinal(cmmh_start_ordinal, cells.size());
                    if (cmmh_helper_paired_formal)
                    {
                        if (!cmmh_helper_config.enabled)
                            throw std::invalid_argument(
                                "--cmmh_helper_paired_formal requires an enabled helper configuration");
                        cells = diskann::make_cmmh_helper_paired_formal_cells(cells);
                        active_cells = diskann::CmmhActiveCellRange{0, cells.size()};
                    }
                }
                if (data_type != "uint8" || metric != diskann::Metric::L2)
                    throw std::invalid_argument("Formal BigANN CMM-H plan requires --data_type uint8 --dist_fn l2");
                if (!query_filters.empty())
                    throw std::invalid_argument("Formal BigANN CMM-H plan does not support query filters");
                if (cmmh_helper_block0_formal)
                {
                    diskann::validate_formal_cmmh_exp31_runtime(
                        K, Lvec, W, num_threads, cmmh_numa_node, search_io_limit, use_reorder_data, cmmh_cpu_prefetch,
                        cmmh_helper_config.enabled, cmmh_helper_config.workers, cmmh_helper_config.queue_depth,
                        cmmh_helper_config.lookahead);
                }
                else
                {
                    diskann::validate_formal_cmmh_exp28_runtime(K, Lvec, W, num_threads, cmmh_numa_node,
                                                                search_io_limit, use_reorder_data);
                }
                if (!timing_policy_control_supplied ||
                    cmmh_timing_policy != diskann::CmmhTimingPolicy::ClockMonotonicRawPrimaryV1)
                {
                    throw std::invalid_argument(
                        "Formal BigANN360M CMM-H plan requires explicit --cmmh_timing_policy clock-monotonic-raw-primary-v1");
                }
            }
            else
            {
                if (start_ordinal_control_supplied)
                    throw std::invalid_argument("--cmmh_start_ordinal is valid only with a formal CMMH_CELL_PLAN_V2");
                throw std::invalid_argument(
                    "CMMH_CELL_PLAN_V1 is parser-test compatibility only; experiment plans require strict V2");
            }
            if (!cmmh_wait_for_go)
            {
                throw std::invalid_argument(
                    "multi-layout CMM-H plans require --cmmh_wait_for_go so residency/PFN/cache-state gates cannot be skipped");
            }
        }
        else
        {
            if (start_ordinal_control_supplied)
                throw std::invalid_argument("--cmmh_start_ordinal is valid only with a formal CMMH_CELL_PLAN_V2");
            if (cmmh_helper_paired_formal)
                throw std::invalid_argument(
                    "--cmmh_helper_paired_formal requires a formal CMMH_CELL_PLAN_V2");
            if (cmmh_helper_block0_formal)
                throw std::invalid_argument(
                    "--cmmh_helper_block0_formal requires a formal CMMH_CELL_PLAN_V2");
            if (!query_file_supplied || query_file.empty())
            {
                throw std::invalid_argument("single-cell mode requires --query_file");
            }
            if (index_path_prefix.empty() || result_path_prefix.empty())
            {
                throw std::invalid_argument(
                    "single-cell mode requires --index_path_prefix and --result_path");
            }
            if (disk_index_file.empty())
            {
                disk_index_file = index_path_prefix + "_disk.index";
            }
            cells.push_back(diskann::CmmhCell{layout_map_file.empty() ? "identity" : "single-relayout",
                                              index_path_prefix, disk_index_file, layout_map_file, result_path_prefix,
                                              query_file, gt_file, query_ids_file});
            base_cell_count = cells.size();
            if (cmmh_helper_pair_smoke)
            {
                if (storage_backend != "cmmh" || !cmmh_wait_for_go || !cmmh_helper_config.enabled)
                    throw std::invalid_argument(
                        "--cmmh_helper_pair_smoke requires CMM-H, --cmmh_wait_for_go, and an enabled helper config");
                if (Lvec.size() != 1 || query_filters.size() != 0)
                    throw std::invalid_argument(
                        "--cmmh_helper_pair_smoke requires exactly one L value and no query filters");
                cells = diskann::make_cmmh_helper_pair_cells(cells.front());
                active_cells.cell_count = 2;
            }
        }
        const bool retained_helper_pair =
            cmmh_helper_pair_smoke || cmmh_helper_paired_formal || cmmh_helper_block0_formal;
        const auto cell_count_provenance =
            diskann::make_cmmh_cell_count_provenance(base_cell_count, cells.size(), retained_helper_pair);
        if (active_cells.start_ordinal != 0 || active_cells.cell_count != cell_count_provenance.measurement_cell_count)
            throw std::logic_error("CMM-H active cells differ from the complete measurement-cell set");

        const diskann::TscCalibration tsc_calibration = diskann::calibrate_tsc();
        if (storage_backend == "cmmh" &&
            cmmh_timing_policy == diskann::CmmhTimingPolicy::CpuidInvariantTscV1 &&
            !tsc_calibration.invariant_tsc_cpuid)
        {
            throw std::runtime_error(
                "--cmmh_timing_policy cpuid-invariant-tsc-v1 requires CPUID invariant TSC; select the explicit raw-primary policy when appropriate");
        }

        std::shared_ptr<diskann::CmmhIndexBacking> cmmh_backing;
        diskann::FlashIndexBackend backend = diskann::FlashIndexBackend::Ssd;
        if (storage_backend == "cmmh")
        {
            if (cmmh_numa_node < 0)
            {
                throw std::invalid_argument("CMM-H mode requires explicit --cmmh_numa_node (expected 1)");
            }
            if (cmmh_allocation_bytes == 0)
            {
                throw std::invalid_argument("CMM-H mode requires explicit positive --cmmh_allocation_bytes");
            }
            if (num_nodes_to_cache != 0)
            {
                throw std::invalid_argument("formal CMM-H mode requires --num_nodes_to_cache 0");
            }
            if (plan_has_per_cell_queries && cmmh_allocation_bytes != 92160004096ULL)
            {
                throw std::invalid_argument(
                    "Formal BigANN360M CMM-H plan requires --cmmh_allocation_bytes 92160004096");
            }
            if (plan_has_per_cell_queries && !cmmh_zero_copy)
            {
                throw std::invalid_argument("Formal BigANN360M CMM-H plan requires --cmmh_zero_copy true");
            }
            if (plan_has_per_cell_queries &&
                (!node_cache_control_supplied || !zero_copy_control_supplied || !cpu_prefetch_control_supplied ||
                 !helper_load_control_supplied || !helper_workers_control_supplied ||
                 !helper_queue_depth_control_supplied || !helper_lookahead_control_supplied))
            {
                throw std::invalid_argument(
                    "Formal BigANN360M plan requires explicit node-cache, zero-copy, CPU-prefetch, helper-load, "
                    "helper-workers, helper-queue-depth, and helper-lookahead controls");
            }
            backend = diskann::FlashIndexBackend::CmmhSystemRam;
            cmmh_backing = std::make_shared<diskann::CmmhIndexBacking>(cmmh_numa_node, cmmh_allocation_bytes);
        }
        else if (cmmh_numa_node != -1 || cmmh_allocation_bytes != 0 || cmmh_wait_for_go || cmmh_cpu_prefetch ||
                 cmmh_helper_load || cmmh_helper_workers != 0 || cmmh_helper_queue_depth != 0 ||
                 cmmh_helper_lookahead != 0 || helper_load_control_supplied || helper_workers_control_supplied ||
                 helper_queue_depth_control_supplied || helper_lookahead_control_supplied || !cmmh_zero_copy ||
                 timing_policy_control_supplied)
        {
            throw std::invalid_argument("CMM-H-only arguments were supplied to an SSD run");
        }

        diskann::cout << "DISKANN_BUILD_PROVENANCE"
                      << " git_commit=" << DISKANN_GIT_COMMIT << " git_dirty=" << DISKANN_GIT_DIRTY
                      << " compiled_backend=" << compiled_backend << " compiler=" << DISKANN_COMPILER_ID << '-'
                      << DISKANN_COMPILER_VERSION << " build_date=" << std::quoted(__DATE__)
                      << " build_time=" << std::quoted(__TIME__)
                      << std::endl;
        const std::string search_lists = diskann::format_cmmh_search_list_csv(Lvec);
        diskann::cout << "CMMH_RUN_CONFIG"
                      << " formal_v2=" << (plan_has_per_cell_queries ? 1 : 0) << " cells=" << active_cells.cell_count
                      << " full_cell_count=" << cells.size() << " active_start_ordinal=" << active_cells.start_ordinal
                      << " active_cell_count=" << active_cells.cell_count
                      << " base_cell_count=" << cell_count_provenance.base_cell_count
                      << " measurement_cell_count=" << cell_count_provenance.measurement_cell_count
                      << " expected_nodes=" << (plan_has_per_cell_queries ? 360000000ULL : 0ULL)
                      << " numa_node=" << cmmh_numa_node << " allocation_bytes=" << cmmh_allocation_bytes
                      << " zero_copy=" << (cmmh_zero_copy ? 1 : 0) << " cpu_prefetch=" << (cmmh_cpu_prefetch ? 1 : 0)
                      << " helper_load=" << (cmmh_helper_load ? 1 : 0) << " helper_workers=" << cmmh_helper_workers
                      << " helper_queue_depth=" << cmmh_helper_queue_depth
                      << " helper_lookahead=" << cmmh_helper_lookahead
                      << " helper_pair_smoke=" << (cmmh_helper_pair_smoke ? 1 : 0)
                      << " helper_paired_formal=" << (cmmh_helper_paired_formal ? 1 : 0)
                      << " helper_block0_formal=" << (cmmh_helper_block0_formal ? 1 : 0)
                      << " retained_stage_pairs=" << (retained_helper_pair ? cell_count_provenance.base_cell_count : 0)
                      << " helper_page_bytes=" << diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES
                      << " helper_load_bytes=" << diskann::CmmhHelperLoadPrefetcher::LOAD_BYTES
                      << " helper_affinity=inherit-creator-cpu-mask helper_automatic_pinning=0"
                      << " wait_for_go=" << (cmmh_wait_for_go ? 1 : 0) << " recall_at=" << K
                      << " search_list_count=" << Lvec.size() << " search_list=" << (Lvec.empty() ? 0 : Lvec.front())
                      << " search_lists=" << search_lists << " beamwidth=" << W << " threads=" << num_threads
                      << " search_io_limit=" << search_io_limit << " use_reorder_data=" << (use_reorder_data ? 1 : 0)
                      << " timing_policy=" << diskann::cmmh_timing_policy_name(cmmh_timing_policy) << std::endl;
        const bool raw_primary = diskann::monotonic_raw_is_primary(cmmh_timing_policy);
        uint64_t monotonic_raw_resolution_ns = 0;
        if (raw_primary)
        {
            const int resolution_error =
                diskann::read_monotonic_raw_resolution_ns(monotonic_raw_resolution_ns);
            if (resolution_error != 0)
                throw std::runtime_error("clock_getres(CLOCK_MONOTONIC_RAW) failed, errno=" +
                                         std::to_string(resolution_error));
        }
        diskann::cout << "TIMING_PROVENANCE"
                      << " policy=" << diskann::cmmh_timing_policy_name(cmmh_timing_policy)
                      << " clock_id=" << (raw_primary ? "CLOCK_MONOTONIC_RAW" : "RDTSCP")
                      << " unit=" << (raw_primary ? "ns" : "cycles-calibrated-us")
                      << " query_stats_schema=" << (raw_primary ? "cmmh-query-stats/v3" : "cmmh-query-stats/v2")
                      << " clock_getres_ns=" << (raw_primary ? monotonic_raw_resolution_ns : 0)
                      << std::endl;
        diskann::cout << "TSC_PROVENANCE"
                      << " role=" << (raw_primary ? "diagnostic-raw-cycles-only" : "primary-calibrated-cycles")
                      << " conversion=" << (raw_primary ? "forbidden" : "allowed")
                      << " method="
                      << (raw_primary ? "rdtscp-clock-monotonic-raw" : "rdtscp-clock_monotonic-raw")
                      << " hz=" << std::setprecision(17) << tsc_calibration.hz << " samples=" << tsc_calibration.samples
                      << " requested_interval_ns=" << tsc_calibration.requested_interval_ns
                      << " max_deviation_ppm=" << tsc_calibration.max_deviation_ppm
                      << " rdtscp_aux=" << tsc_calibration.rdtscp_aux
                      << " invariant_tsc_cpuid=" << (tsc_calibration.invariant_tsc_cpuid ? 1 : 0)
                      << " nominal_frequency_fallback=none" << std::setprecision(6) << std::endl;

        auto run_cell = [&](auto data_tag, auto label_tag, const diskann::CmmhCell &cell,
                            const diskann::FlashIndexRuntimeConfig &runtime_config) {
            using DataT = decltype(data_tag);
            using LabelT = decltype(label_tag);
            return search_disk_index<DataT, LabelT>(
                metric, cell.index_path_prefix, cell.disk_index_file, cell.result_path, cell.query_file, cell.gt_file,
                cell.query_ids_file, num_threads, K, W, num_nodes_to_cache, search_io_limit, Lvec, fail_if_recall_below,
                query_filters, runtime_config, cell.name, plan_has_per_cell_queries, tsc_calibration, cmmh_wait_for_go,
                use_reorder_data);
        };

        for (size_t active_ordinal = 0; active_ordinal < active_cells.cell_count; ++active_ordinal)
        {
            const size_t logical_ordinal = active_cells.start_ordinal + active_ordinal;
            const auto &cell = cells[logical_ordinal];
            const bool helper_pair_first_cell = retained_helper_pair && active_ordinal % 2 == 0;
            const bool helper_pair_enabled =
                retained_helper_pair && diskann::cmmh_helper_pair_enabled_for_cell(cell);
            if (cmmh_backing)
            {
                if (!retained_helper_pair || helper_pair_first_cell)
                    cmmh_backing->stage_file(cell.disk_index_file);
                const uint64_t expected_generation =
                    retained_helper_pair ? active_ordinal / 2 + 1 : active_ordinal + 1;
                if (cmmh_backing->generation() != expected_generation)
                    throw std::logic_error("CMM-H app-stage generation differs from the retained-stage protocol");
                if (plan_has_per_cell_queries && active_ordinal == 0)
                {
                    if (cmmh_backing->generation() != 1)
                        throw std::logic_error("CMM-H first formal stage did not produce generation=1");
                    cmmh_backing->emit_verification_hooks(diskann::cout, cell.name);
                    diskann::cmmh_staged_ack_gate(cell.name, std::cin, diskann::cout);
                }
            }

            diskann::FlashIndexRuntimeConfig runtime_config;
            runtime_config.backend = backend;
            runtime_config.zero_copy = cmmh_zero_copy;
            runtime_config.cpu_prefetch = cmmh_cpu_prefetch;
            runtime_config.helper_load =
                retained_helper_pair && !helper_pair_enabled ? diskann::CmmhHelperLoadConfig{} : cmmh_helper_config;
            runtime_config.timing_policy = cmmh_timing_policy;
            runtime_config.layout_map_file = cell.layout_map_file;
            runtime_config.cmmh_backing = cmmh_backing;

            int cell_result = -1;
            if (!query_filters.empty() && label_type == "ushort")
            {
                if (data_type == "float")
                    cell_result = run_cell(float{}, uint16_t{}, cell, runtime_config);
                else if (data_type == "int8")
                    cell_result = run_cell(int8_t{}, uint16_t{}, cell, runtime_config);
                else if (data_type == "uint8")
                    cell_result = run_cell(uint8_t{}, uint16_t{}, cell, runtime_config);
            }
            else
            {
                if (data_type == "float")
                    cell_result = run_cell(float{}, uint32_t{}, cell, runtime_config);
                else if (data_type == "int8")
                    cell_result = run_cell(int8_t{}, uint32_t{}, cell, runtime_config);
                else if (data_type == "uint8")
                    cell_result = run_cell(uint8_t{}, uint32_t{}, cell, runtime_config);
            }
            if (cell_result != 0)
            {
                throw std::runtime_error("CMM-H cell failed: " + cell.name);
            }
            if (cmmh_backing)
            {
                diskann::cout << "CMMH_POST_MEASUREMENT_HOOK"
                              << " cell=" << cell.name
                              << " required=" << std::quoted("cylon-counters,pfn-digest,ftl-state") << std::endl;
                cmmh_backing->emit_verification_hooks(diskann::cout, cell.name);
                diskann::cmmh_measured_ack_gate(cell.name, cmmh_wait_for_go, std::cin, diskann::cout);
            }
            diskann::cout << "CMMH_CELL_DONE cell=" << cell.name
                          << " backing_generation=" << (cmmh_backing ? cmmh_backing->generation() : 0) << std::endl;
        }
        return 0;
    }
    catch (const std::exception &e)
    {
        std::cout << std::string(e.what()) << std::endl;
        diskann::cerr << "Index search failed." << std::endl;
        return -1;
    }
}
