#include "qemu/osdep.h"
#include "hw/femu/nand-stats.h"
#include "qapi/error.h"
#include "qapi/qmp/qdict.h"
#include "qapi/qmp/qjson.h"

static void test_reset_snapshot(void)
{
    FemuNandStats stats;
    FemuNandSnapshot first, second;

    femu_nand_stats_init(&stats);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        femu_nand_stats_read(&stats, i);
    }
    femu_nand_stats_unmapped_program(&stats);
    femu_nand_stats_prefetch_page(&stats, false);
    femu_nand_stats_prefetch_page(&stats, true);
    first = femu_nand_stats_snapshot(&stats);
    second = femu_nand_stats_snapshot(&stats);
    g_assert_cmpmem(&first, sizeof(first), &second, sizeof(second));
    femu_nand_stats_reset(&stats);
    second = femu_nand_stats_snapshot(&stats);
    g_assert_cmpuint(second.generation, ==, 1);
    g_assert_cmpuint(second.cxl_read_unmapped_programs, ==, 0);
    g_assert_cmpuint(first.prefetch_new_pages, ==, 1);
    g_assert_cmpuint(first.prefetch_resident_skips, ==, 1);
    g_assert_cmpuint(second.prefetch_new_pages, ==, 0);
    g_assert_cmpuint(second.prefetch_resident_skips, ==, 0);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        g_assert_cmpuint(first.reads[i], ==, 1);
        g_assert_cmpuint(second.reads[i], ==, 0);
    }
    femu_nand_stats_read(&stats, FEMU_NAND_CXL_DEMAND_READ);
    second = femu_nand_stats_snapshot(&stats);
    g_assert_cmpuint(second.reads[FEMU_NAND_CXL_DEMAND_READ], ==, 1);
    femu_nand_stats_destroy(&stats);
}

static void test_json(void)
{
    FemuNandStats stats;
    char *json;
    QObject *obj;
    QDict *dict;

    femu_nand_stats_init(&stats);
    femu_nand_stats_read(&stats, FEMU_NAND_CXL_DEMAND_READ);
    femu_nand_stats_read(&stats, FEMU_NAND_GC);
    femu_nand_stats_unmapped_program(&stats);
    femu_nand_stats_prefetch_page(&stats, false);
    femu_nand_stats_prefetch_page(&stats, true);
    json = femu_nand_stats_json(&stats, 4096);
    obj = qobject_from_json(json, &error_abort);
    dict = qobject_to(QDict, obj);
    g_assert_nonnull(dict);
    g_assert_cmpstr(qdict_get_str(dict, "schema"), ==, "femu-nand-reads-v2");
    g_assert_cmpint(qdict_get_int(dict, "total"), ==, 2);
    g_assert_cmpint(qdict_get_int(dict, "cxl_demand_read"), ==, 1);
    g_assert_cmpint(qdict_get_int(dict, "cxl_read_unmapped_programs"), ==, 1);
    g_assert_cmpint(qdict_get_int(dict, "prefetch"), ==, 0);
    g_assert_cmpint(qdict_get_int(dict, "prefetch_new_pages"), ==, 1);
    g_assert_cmpint(qdict_get_int(dict, "prefetch_resident_skips"), ==, 1);
    g_assert_cmpstr(qdict_get_str(dict, "prefetch_page_count_point"), ==, "cache_admission");
    g_assert_cmpint(qdict_get_int(dict, "page_bytes"), ==, 4096);
    qobject_unref(obj);
    g_free(json);
    femu_nand_stats_destroy(&stats);
}

static void *increment_thread(void *opaque)
{
    for (int i = 0; i < 10000; i++) {
        femu_nand_stats_read(opaque, FEMU_NAND_CXL_DEMAND_READ);
        femu_nand_stats_prefetch_page(opaque, i % 2 == 0);
    }
    return NULL;
}

static void test_concurrent(void)
{
    FemuNandStats stats;
    QemuThread threads[4];
    FemuNandSnapshot s;

    femu_nand_stats_init(&stats);
    for (int i = 0; i < 4; i++) {
        qemu_thread_create(&threads[i], "nand-test", increment_thread, &stats,
                           QEMU_THREAD_JOINABLE);
    }
    for (int i = 0; i < 200; i++) {
        s = femu_nand_stats_snapshot(&stats);
        g_assert_cmpuint(s.reads[FEMU_NAND_CXL_DEMAND_READ], <=, 40000);
    }
    for (int i = 0; i < 4; i++) {
        qemu_thread_join(&threads[i]);
    }
    s = femu_nand_stats_snapshot(&stats);
    g_assert_cmpuint(s.reads[FEMU_NAND_CXL_DEMAND_READ], ==, 40000);
    g_assert_cmpuint(s.prefetch_new_pages, ==, 20000);
    g_assert_cmpuint(s.prefetch_resident_skips, ==, 20000);
    /* Exercise reset racing with issue: attribution follows the mutex boundary. */
    qemu_thread_create(&threads[0], "nand-test", increment_thread, &stats,
                       QEMU_THREAD_JOINABLE);
    for (int i = 0; i < 200; i++) {
        femu_nand_stats_reset(&stats);
    }
    qemu_thread_join(&threads[0]);
    s = femu_nand_stats_snapshot(&stats);
    g_assert_cmpuint(s.generation, ==, 200);
    g_assert_cmpuint(s.reads[FEMU_NAND_CXL_DEMAND_READ], <=, 10000);
    femu_nand_stats_reset(&stats);
    s = femu_nand_stats_snapshot(&stats);
    g_assert_cmpuint(s.reads[FEMU_NAND_CXL_DEMAND_READ], ==, 0);
    g_assert_cmpuint(s.prefetch_new_pages, ==, 0);
    g_assert_cmpuint(s.prefetch_resident_skips, ==, 0);
    femu_nand_stats_destroy(&stats);
}

static void test_query_mmio(void)
{
    FemuNandStats stats;
    FemuNandSnapshot latch = {0};
    bool valid = false;
    femu_nand_stats_init(&stats);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0, 8), ==, FEMU_QUERY_NAND_MAGIC);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 8, 8), ==, FEMU_QUERY_NAND_ABI);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x18, 8), ==, UINT64_MAX);
    femu_nand_stats_read(&stats, FEMU_NAND_CXL_DEMAND_READ);
    femu_nand_stats_read(&stats, FEMU_NAND_NVME_READ);
    femu_nand_stats_unmapped_program(&stats);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x10, 8), ==, 1);
    femu_nand_stats_reset(&stats);
    /* Reset after latching cannot tear a single snapshot across registers. */
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x18, 8), ==, 0);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x20, 8), ==, 2);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x28, 8), ==, 1);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x30, 8), ==, 1);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x10, 2), ==, UINT64_MAX);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x11, 8), ==, UINT64_MAX);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x38, 8), ==, UINT64_MAX);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x10, 8), ==, 0);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x18, 8), ==, 1);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x10, 8), ==, 0);
    g_assert_cmpuint(femu_nand_stats_snapshot(&stats).generation, ==, 1);
    femu_nand_stats_destroy(&stats);
}

static uint64_t split_read(FemuNandStats *s, FemuNandSnapshot *l, bool *valid,
                           uint64_t offset)
{
    uint64_t low = femu_query_nand_read(s, l, valid, offset, 4);
    uint64_t high = femu_query_nand_read(s, l, valid, offset + 4, 4);
    return low | (high << 32);
}

static void test_query_split_mmio(void)
{
    FemuNandStats stats;
    FemuNandSnapshot latch = {0};
    bool valid = false;
    femu_nand_stats_init(&stats);
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0), ==, FEMU_QUERY_NAND_MAGIC);
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 8), ==, FEMU_QUERY_NAND_ABI);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x14, 4), ==, UINT32_MAX);
    /* Exercise carry and reset between two bus fragments without billions
     * of requests. This isolated unit fixture has no concurrent workers.
     */
    stats.value.reads[FEMU_NAND_CXL_DEMAND_READ] = UINT64_C(0x12345678ffffffff);
    stats.value.generation = UINT64_C(0x2222222233333333);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x10, 4), ==, UINT32_MAX);
    femu_nand_stats_read(&stats, FEMU_NAND_CXL_DEMAND_READ);
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x14, 4), ==, 0x12345678);
    femu_nand_stats_reset(&stats);
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0x18), ==, UINT64_C(0x2222222233333333));
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0x20), ==, UINT64_C(0x12345678ffffffff));
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0x10), ==, 0);
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0x18), ==, UINT64_C(0x2222222233333334));
    g_assert_cmpuint(femu_query_nand_read(&stats, &latch, &valid, 0x12, 4), ==, UINT64_MAX);
    g_assert_cmpuint(split_read(&stats, &latch, &valid, 0x38), ==, UINT64_MAX);
    femu_nand_stats_destroy(&stats);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/nand-stats/reset-snapshot", test_reset_snapshot);
    g_test_add_func("/nand-stats/json", test_json);
    g_test_add_func("/nand-stats/concurrent", test_concurrent);
    g_test_add_func("/nand-stats/query-mmio", test_query_mmio);
    g_test_add_func("/nand-stats/query-split-mmio", test_query_split_mmio);
    return g_test_run();
}
