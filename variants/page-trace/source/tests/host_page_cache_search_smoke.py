#!/usr/bin/env python3
"""Bounded EXP-34 functional smoke: 256-vector fixture, 32 queries, 1 MiB cache.

Preserves commands, generated tiny fixtures, raw logs, and outputs. Does not hash
anything, touch NVMe/VM, or inspect/rebuild any production index. NUMA placement
is real (no syscall mocking); --numa-node must name allocatable local RAM.
"""

import argparse
import csv
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-binary", type=Path, required=True)
    parser.add_argument("--search-binary", type=Path, required=True)
    parser.add_argument("--output-parent", type=Path, required=True)
    parser.add_argument("--numa-node", type=int, default=0)
    parser.add_argument("--unavailable-node", type=int, default=1)
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1]
    fixture = source / "rust/diskann/tests/data/siftsmall_learn_256pts.fbin"
    if fixture.stat().st_size != 8 + 256 * 128 * 4:
        raise RuntimeError("refusing non-tiny fixture")
    blob = fixture.read_bytes()
    if struct.unpack_from("<II", blob) != (256, 128):
        raise RuntimeError("fixture shape mismatch")
    args.output_parent.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="host-cache-smoke-", dir=args.output_parent))
    print(f"OUTPUT_DIR={output}", flush=True)
    cpu = min(os.sched_getaffinity(0))
    commands = []
    env = dict(os.environ, OMP_NUM_THREADS="1", MKL_NUM_THREADS="1")

    def run(name, command, control=None, expect_failure=False):
        command = [str(part) for part in command]
        commands.append({"name": name, "argv": command, "stdin": control,
                         "environment": {key: env[key] for key in
                                         ("OMP_NUM_THREADS", "MKL_NUM_THREADS", "LD_LIBRARY_PATH", "LD_PRELOAD")
                                         if key in env}})
        (output / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        print(shlex.join(command), flush=True)
        with (output / f"{name}.log").open("w") as log:
            result = subprocess.run(command, input=control, text=True, stdout=log,
                                    stderr=subprocess.STDOUT, env=env, timeout=180)
        if bool(result.returncode) != expect_failure:
            raise RuntimeError(f"unexpected exit {result.returncode}; see {output / (name + '.log')}")
        return (output / f"{name}.log").read_text()

    # First 32 vectors as queries; exact brute-force L2 ground truth. This is
    # only 32*256*128 scalar dimensions, independent of production datasets.
    floats = struct.unpack_from("<32768f", blob, 8)
    vectors = [floats[row * 128:(row + 1) * 128] for row in range(256)]
    query = output / "query.fbin"
    query.write_bytes(struct.pack("<II", 32, 128) + blob[8:8 + 32 * 128 * 4])
    ids, distances = [], []
    for vector in vectors[:32]:
        best = sorted((sum((a - b) ** 2 for a, b in zip(vector, other)), index)
                      for index, other in enumerate(vectors))[:10]
        ids.extend(index for _, index in best)
        distances.extend(distance for distance, _ in best)
    truth = output / "truth.bin"
    truth.write_bytes(struct.pack("<II", 32, 10) + struct.pack("<320I", *ids) +
                      struct.pack("<320f", *distances))

    prefix = output / "tiny"
    run("build", ["taskset", "-c", cpu, args.build_binary, "--data_type", "float", "--dist_fn", "l2",
                  "--data_path", fixture, "--index_path_prefix", prefix, "--search_DRAM_budget", "0.01",
                  "--build_DRAM_budget", "0.1", "--num_threads", "1", "--max_degree", "4", "--Lbuild", "10"])
    common = ["taskset", "-c", cpu, args.search_binary, "--storage_backend", "ssd", "--data_type", "float",
              "--dist_fn", "l2", "--index_path_prefix", prefix, "--disk_index_file", str(prefix) + "_disk.index",
              "--query_file", query, "--gt_file", truth, "--recall_at", "10", "--search_list", "20", "30",
              "--beamwidth", "2", "--num_threads", "1", "--num_nodes_to_cache", "0",
              "--cmmh_timing_policy", "clock-monotonic-raw-primary-v1",
              "--exp33_cell_name", "B", "--exp33_wait_for_go"]
    control = "EXP33_GO_L B 20\nEXP33_ACK_L B 20\nEXP33_GO_L B 30\nEXP33_ACK_L B 30\n"
    logs = {}
    for name, extra in [("disabled", []),
                        ("enabled", ["--host_cache_mib", "1", "--host_cache_numa_node", args.numa_node]),
                        ("preserve", ["--host_cache_mib", "1", "--host_cache_numa_node", args.numa_node,
                                      "--host_cache_reset_policy", "preserve"])]:
        logs[name] = run(name, common + ["--result_path", output / name] + extra, control)

    failure = run("unavailable-node", common + ["--result_path", output / "unavailable", "--host_cache_mib", "1",
                                               "--host_cache_numa_node", args.unavailable_node], control,
                  expect_failure=True)
    if "HostPageCache: requested NUMA node" not in failure or "EXP33_L_READY" in failure:
        raise RuntimeError("unavailable NUMA node was not rejected before READY")

    summary = {"cpu": cpu, "numa_node": args.numa_node, "query_count": 32,
               "cache_bytes": 1048576, "results": {}, "unavailable_node_rejected_before_ready": True}
    for name in ("enabled", "preserve"):
        config_line = next(line for line in logs[name].splitlines() if line.startswith("HOST_PAGE_CACHE_CONFIG "))
        if f"observed_numa_node={args.numa_node} placement_verified=1" not in config_line:
            raise RuntimeError("requested cache residency was not verified")
        summary[name + "_placement"] = config_line

    for search_l in (20, 30):
        with (output / f"disabled_{search_l}_query_stats.csv").open() as file:
            base_rows = list(csv.DictReader(file))
        for name in ("enabled", "preserve"):
            for suffix in ("idx_uint32.bin", "dists_float.bin"):
                if (output / f"disabled_{search_l}_{suffix}").read_bytes() != (output / f"{name}_{search_l}_{suffix}").read_bytes():
                    raise RuntimeError(f"cache changed result {suffix}")
            with (output / f"{name}_{search_l}_query_stats.csv").open() as file:
                rows = list(csv.DictReader(file))
            if len(rows) != 32 or len(base_rows) != 32:
                raise RuntimeError("query stats row count mismatch")
            stable_fields = [key for key in ("n_ios", "n_cmps", "n_hops", "query_ordinal", "query_id") if key in rows[0]]
            for base, actual in zip(base_rows, rows):
                if any(base[key] != actual[key] for key in stable_fields):
                    raise RuntimeError("cache changed logical search counters")
            stats_line = next(line for line in logs[name].splitlines()
                              if line.startswith("HOST_PAGE_CACHE_STATS ") and f" l={search_l} " in line)
            stats = dict(token.split("=", 1) for token in stats_line.split()[1:])
            for key in ("requests", "page_hits", "page_misses", "pread_calls", "bytes_read", "evictions"):
                stats[key] = int(stats[key])
            if stats["page_hits"] <= 0 or stats["page_hits"] + stats["page_misses"] != stats["requests"]:
                raise RuntimeError("invalid cache page counters or no persistent-query hits")
            if stats["pread_calls"] != stats["page_misses"] or stats["bytes_read"] != stats["pread_calls"] * 4096:
                raise RuntimeError("actual pread counters mismatch")
            if "n_ios" in stable_fields and sum(int(row["n_ios"]) for row in rows) != stats["requests"]:
                raise RuntimeError("logical request count disagrees with query rows")
            result_ids = struct.unpack_from("<320I", (output / f"{name}_{search_l}_idx_uint32.bin").read_bytes(), 8)
            recall = sum(len(set(result_ids[row * 10:(row + 1) * 10]) & set(ids[row * 10:(row + 1) * 10]))
                         for row in range(32)) / 320
            summary["results"][f"{name}_L{search_l}"] = {"exact_ids_and_distances": True,
                                                       "recall_at_10": recall, "cache_stats": stats,
                                                       "equal_logical_fields": stable_fields}
    (output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2))
    print("host_page_cache_search_smoke: PASS")


if __name__ == "__main__":
    main()
