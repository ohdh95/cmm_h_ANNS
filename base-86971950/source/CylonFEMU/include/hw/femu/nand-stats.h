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

void femu_nand_stats_init(FemuNandStats *stats);
void femu_nand_stats_destroy(FemuNandStats *stats);
void femu_nand_stats_read(FemuNandStats *stats, FemuNandOrigin origin);
void femu_nand_stats_unmapped_program(FemuNandStats *stats);
void femu_nand_stats_prefetch_page(FemuNandStats *stats, bool already_resident);
void femu_nand_stats_reset(FemuNandStats *stats);
FemuNandSnapshot femu_nand_stats_snapshot(FemuNandStats *stats);
char *femu_nand_stats_json(FemuNandStats *stats, uint64_t page_bytes);

#endif
