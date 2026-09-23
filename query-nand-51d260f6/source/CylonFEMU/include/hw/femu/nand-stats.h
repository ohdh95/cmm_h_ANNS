/* Model-issued NAND page reads, not CPU/CXL transactions or cache hit rate. */
#ifndef FEMU_NAND_STATS_H
#define FEMU_NAND_STATS_H

#include "qemu/thread.h"

typedef enum FemuNandOrigin {
    FEMU_NAND_CXL_DEMAND_READ,
    FEMU_NAND_CXL_WRITE_FETCH,
    FEMU_NAND_NVME_READ,
    FEMU_NAND_NVME_WRITE_FETCH,
    FEMU_NAND_PREFETCH,
    FEMU_NAND_GC,
    FEMU_NAND_OTHER,
    FEMU_NAND_ORIGIN_COUNT,
} FemuNandOrigin;

typedef struct FemuNandSnapshot {
    uint64_t generation;
    uint64_t reads[FEMU_NAND_ORIGIN_COUNT];
    /* A read of an unmapped LPN programs a page in upstream Cylon. */
    uint64_t cxl_read_unmapped_programs;
    /* Logical Next-N cache admissions, NOT modeled NAND reads. */
    uint64_t prefetch_new_pages;
    uint64_t prefetch_resident_skips;
} FemuNandSnapshot;

typedef struct FemuNandStats {
    QemuMutex lock;
    FemuNandSnapshot value;
} FemuNandStats;

/* Opt-in EXP43 read-only telemetry in a reserved part of NVMe BAR0.
 * CXL device-memory accesses do not use this aperture. An aligned 64-bit read
 * of DEMAND latches a coherent snapshot; subsequent register reads use it.
 * Single diagnostic reader only. Neither snapshot nor writes reset anything.
 */
#define FEMU_QUERY_NAND_BASE 0xe00
#define FEMU_QUERY_NAND_END  0xe40
#define FEMU_QUERY_NAND_MAGIC UINT64_C(0x315952514e4c5943)
#define FEMU_QUERY_NAND_ABI   ((UINT64_C(4096) << 32) | 1)
uint64_t femu_query_nand_read(FemuNandStats *stats, FemuNandSnapshot *latch,
                            bool *valid, uint64_t offset, unsigned size);

void femu_nand_stats_init(FemuNandStats *stats);
void femu_nand_stats_destroy(FemuNandStats *stats);
void femu_nand_stats_read(FemuNandStats *stats, FemuNandOrigin origin);
void femu_nand_stats_unmapped_program(FemuNandStats *stats);
void femu_nand_stats_prefetch_page(FemuNandStats *stats, bool already_resident);
void femu_nand_stats_reset(FemuNandStats *stats);
FemuNandSnapshot femu_nand_stats_snapshot(FemuNandStats *stats);
char *femu_nand_stats_json(FemuNandStats *stats, uint64_t page_bytes);

#endif
