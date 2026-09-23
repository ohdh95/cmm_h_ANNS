#include "qemu/osdep.h"
#include "hw/femu/nand-stats.h"

void femu_nand_stats_init(FemuNandStats *stats)
{
    memset(&stats->value, 0, sizeof(stats->value));
    qemu_mutex_init(&stats->lock);
}

void femu_nand_stats_destroy(FemuNandStats *stats)
{
    qemu_mutex_destroy(&stats->lock);
}

void femu_nand_stats_read(FemuNandStats *stats, FemuNandOrigin origin)
{
    assert(origin >= 0 && origin < FEMU_NAND_ORIGIN_COUNT);
    qemu_mutex_lock(&stats->lock);
    stats->value.reads[origin]++;
    qemu_mutex_unlock(&stats->lock);
}

void femu_nand_stats_unmapped_program(FemuNandStats *stats)
{
    qemu_mutex_lock(&stats->lock);
    stats->value.cxl_read_unmapped_programs++;
    qemu_mutex_unlock(&stats->lock);
}

void femu_nand_stats_reset(FemuNandStats *stats)
{
    uint64_t generation;

    qemu_mutex_lock(&stats->lock);
    generation = stats->value.generation + 1;
    memset(&stats->value, 0, sizeof(stats->value));
    stats->value.generation = generation;
    qemu_mutex_unlock(&stats->lock);
}

void femu_nand_stats_prefetch_page(FemuNandStats *stats, bool already_resident)
{
    qemu_mutex_lock(&stats->lock);
    if (already_resident) {
        stats->value.prefetch_resident_skips++;
    } else {
        stats->value.prefetch_new_pages++;
    }
    qemu_mutex_unlock(&stats->lock);
}

FemuNandSnapshot femu_nand_stats_snapshot(FemuNandStats *stats)
{
    FemuNandSnapshot snapshot;

    qemu_mutex_lock(&stats->lock);
    snapshot = stats->value;
    qemu_mutex_unlock(&stats->lock);
    return snapshot;
}

static uint64_t query_nand_value(FemuNandStats *stats, FemuNandSnapshot *latch,
                                bool *valid, uint64_t offset, bool refresh)
{
    uint64_t total = 0;
    switch (offset) {
    case 0x00: return FEMU_QUERY_NAND_MAGIC;
    case 0x08: return FEMU_QUERY_NAND_ABI;
    case 0x10:
        if (refresh) {
            *latch = femu_nand_stats_snapshot(stats);
            *valid = true;
        }
        if (!*valid) {
            return UINT64_MAX;
        }
        return latch->reads[FEMU_NAND_CXL_DEMAND_READ];
    default: break;
    }
    if (!*valid) {
        return UINT64_MAX;
    }
    switch (offset) {
    case 0x18: return latch->generation;
    case 0x20:
    case 0x28:
        for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; ++i) {
            total += latch->reads[i];
        }
        return offset == 0x20 ? total : total - latch->reads[FEMU_NAND_CXL_DEMAND_READ];
    case 0x30: return latch->cxl_read_unmapped_programs;
    default: return UINT64_MAX;
    }
}

uint64_t femu_query_nand_read(FemuNandStats *stats, FemuNandSnapshot *latch,
                            bool *valid, uint64_t offset, unsigned size)
{
    uint64_t value;
    /* NVMe BAR0 defaults to 4-byte dispatch in memory_access_size(). One
     * guest MOVQ is consequently split into low/high DWORD reads. Latch on
     * the low half only, retaining it across a concurrent count/reset.
     * Do not change the standard NVMe BAR's access rules.
     */
    if ((size != 4 && size != 8) || (offset & (size - 1))) {
        return UINT64_MAX;
    }
    value = query_nand_value(stats, latch, valid, offset & ~UINT64_C(7),
                             !(offset & 4));
    return size == 8 ? value : (uint32_t)(value >> ((offset & 4) * 8));
}

char *femu_nand_stats_json(FemuNandStats *stats, uint64_t page_bytes)
{
    static const char *names[FEMU_NAND_ORIGIN_COUNT] = {
        "cxl_demand_read", "cxl_write_fetch", "nvme_read", "nvme_write_fetch",
        "prefetch", "gc", "other",
    };
    FemuNandSnapshot s = femu_nand_stats_snapshot(stats);
    GString *json = g_string_new("{\"schema\":\"femu-nand-reads-v2\"");
    uint64_t total = 0;

    g_string_append_printf(json, ",\"generation\":%" PRIu64
                           ",\"page_bytes\":%" PRIu64, s.generation, page_bytes);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        total += s.reads[i];
        g_string_append_printf(json, ",\"%s\":%" PRIu64, names[i], s.reads[i]);
    }
    g_string_append_printf(json, ",\"total\":%" PRIu64
                           ",\"cxl_read_unmapped_programs\":%" PRIu64
                           ",\"prefetch_new_pages\":%" PRIu64
                           ",\"prefetch_resident_skips\":%" PRIu64
                           ",\"prefetch_page_count_point\":\"cache_admission\""
                           ",\"count_point\":\"model_issue\"}",
                           total, s.cxl_read_unmapped_programs,
                           s.prefetch_new_pages, s.prefetch_resident_skips);
    return g_string_free(json, false);
}
