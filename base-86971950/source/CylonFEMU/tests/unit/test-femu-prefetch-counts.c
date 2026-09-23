/* Actual buffer/FIFO code with only NAND flush and SPTE operations stubbed.
 * Next-N cache admissions are deliberately NOT model-issued NAND reads.
 */
#include "qemu/osdep.h"
#include "hw/femu/bbssd/ftl.h"
#include "hw/femu/kvm_ext.h"

typedef struct Fixture {
    struct ssd ssd;
    SsdDramBackend backend;
    FemuNandStats stats;
    struct set set;
} Fixture;

int flush_pg(struct ssd *ssd, lpn_t lpn)
{
    return 0;
}

int femu_kvm_spte_set_mmio_flag(uint64_t gfn, uint64_t uaddr)
{
    return 0;
}

int femu_kvm_spte_clear_mmio_flag(uint64_t gfn, uint64_t uaddr)
{
    return 0;
}

static gint compare_entry(gconstpointer a, gconstpointer b)
{
    lpn_t left = ((const struct buffer_entry *)a)->lpn;
    lpn_t right = ((const struct buffer_entry *)b)->lpn;

    return (left > right) - (left < right);
}

static void fixture_init(Fixture *f, uint64_t capacity)
{
    struct buffer *b;

    memset(f, 0, sizeof(*f));
    femu_nand_stats_init(&f->stats);
    f->ssd.nand_stats = &f->stats;
    f->ssd.sp.tt_pgs = 64;
    b = &f->ssd.dram_buffer;
    b->ssd = &f->ssd;
    b->ssdbackend = &f->backend;
    b->size = capacity;
    b->way = WAY_FULL;
    b->policy = FIFO;
    b->stride = 1;
    b->set_mask = 1;
    b->sets = &f->set;
    b->tree = g_tree_new(compare_entry);
    b->ghost_tree = g_tree_new(compare_entry);
    b->ops.insert_entry = fifo_insert_entry;
    b->ops.evict_victim = fifo_evict_victim;
    QTAILQ_INIT(&f->set.queue);
}

static gboolean free_ghost(gpointer key, gpointer value, gpointer opaque)
{
    g_free(value);
    return false;
}

static void fixture_destroy(Fixture *f)
{
    struct buffer *b = &f->ssd.dram_buffer;
    struct buffer_entry *entry;

    /* Do not use the upstream buffer_clear(), which creates a new tree. */
    while ((entry = QTAILQ_FIRST(&f->set.queue))) {
        QTAILQ_REMOVE(&f->set.queue, entry, b_entry);
        g_tree_remove(b->tree, entry);
        g_free(entry);
    }
    g_assert_cmpint(g_tree_nnodes(b->tree), ==, 0);
    g_tree_destroy(b->tree);
    g_tree_foreach(b->ghost_tree, free_ghost, NULL);
    g_tree_destroy(b->ghost_tree);
    femu_nand_stats_destroy(&f->stats);
}

static void access_page(Fixture *f, lpn_t lpn, int prefetch)
{
    struct buffer *b = &f->ssd.dram_buffer;
    struct buffer_entry *entry = buffer_lookup_entry(b, lpn);

    if (!entry) {
        entry = buffer_entry_init(b, lpn);
    }
    g_assert_nonnull(entry);
    buffer_insert_entry(b, entry, prefetch);
    if (b->size == 0) {
        /* Disabled caches do not take ownership of the caller's entry. */
        g_free(entry);
    }
}

static void assert_counts(Fixture *f, uint64_t new_pages, uint64_t skips)
{
    FemuNandSnapshot s = femu_nand_stats_snapshot(&f->stats);

    g_assert_cmpuint(s.prefetch_new_pages, ==, new_pages);
    g_assert_cmpuint(s.prefetch_resident_skips, ==, skips);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        g_assert_cmpuint(s.reads[i], ==, 0);
    }
    g_assert_cmpuint(s.cxl_read_unmapped_programs, ==, 0);
}

static void assert_order(Fixture *f, const lpn_t *expected, size_t count)
{
    struct buffer_entry *entry;
    size_t seen = 0;

    QTAILQ_FOREACH(entry, &f->set.queue, b_entry) {
        g_assert_cmpuint(seen, <, count);
        g_assert_cmpuint(entry->lpn, ==, expected[seen]);
        seen++;
    }
    g_assert_cmpuint(seen, ==, count);
    g_assert_cmpuint(f->ssd.dram_buffer.entry_cnt, ==, count);
    g_assert_cmpint(g_tree_nnodes(f->ssd.dram_buffer.tree), ==, count);
}

static void test_partial_and_all_resident(void)
{
    Fixture f;
    const lpn_t expected[] = { 2, 4, 0, 1, 3 };

    fixture_init(&f, 16);
    f.ssd.dram_buffer.degree = 4;
    access_page(&f, 2, INSERT_NO_PREFETCH);
    access_page(&f, 4, INSERT_NO_PREFETCH);
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 2, 2);
    assert_order(&f, expected, G_N_ELEMENTS(expected));

    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 2, 6);
    assert_order(&f, expected, G_N_ELEMENTS(expected));
    fixture_destroy(&f);
}

static void test_disabled_and_no_prefetch(void)
{
    Fixture f;

    fixture_init(&f, 8);
    f.ssd.dram_buffer.degree = 0;
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 0, 0);
    f.ssd.dram_buffer.degree = 3;
    access_page(&f, 4, INSERT_NO_PREFETCH);
    assert_counts(&f, 0, 0);
    fixture_destroy(&f);

    fixture_init(&f, 0);
    f.ssd.dram_buffer.degree = 3;
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 0, 0);
    g_assert_cmpuint(f.ssd.dram_buffer.entry_cnt, ==, 0);
    fixture_destroy(&f);
}

static void test_end_of_device(void)
{
    Fixture f;
    const lpn_t expected[] = { 2, 3 };

    fixture_init(&f, 8);
    f.ssd.sp.tt_pgs = 4;
    f.ssd.dram_buffer.degree = 4;
    access_page(&f, 2, INSERT_PREFETCH);
    assert_counts(&f, 1, 0);
    assert_order(&f, expected, G_N_ELEMENTS(expected));
    g_assert_null(buffer_lookup_entry(&f.ssd.dram_buffer, 4));
    fixture_destroy(&f);
}

static void test_readmission_is_an_event(void)
{
    Fixture f;
    const lpn_t expected[] = { 0, 1 };

    fixture_init(&f, 2);
    f.ssd.dram_buffer.degree = 1;
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 1, 0);
    access_page(&f, 2, INSERT_NO_PREFETCH);
    access_page(&f, 3, INSERT_NO_PREFETCH);
    g_assert_null(buffer_lookup_entry(&f.ssd.dram_buffer, 1));

    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 2, 0);
    assert_order(&f, expected, G_N_ELEMENTS(expected));
    fixture_destroy(&f);
}

static void test_residency_is_checked_per_candidate(void)
{
    Fixture f;
    const lpn_t expected[] = { 0, 1, 2 };

    fixture_init(&f, 3);
    f.ssd.dram_buffer.degree = 2;
    access_page(&f, 1, INSERT_NO_PREFETCH);
    access_page(&f, 2, INSERT_NO_PREFETCH);
    access_page(&f, 9, INSERT_NO_PREFETCH);
    /* Demand 0 evicts 1. Admission of candidate 1 then evicts candidate 2. */
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 2, 0);
    assert_order(&f, expected, G_N_ELEMENTS(expected));
    fixture_destroy(&f);
}

static void test_reset_preserves_cache_and_fifo(void)
{
    Fixture f;
    struct buffer_entry *head;
    FemuNandSnapshot s;
    const lpn_t before[] = { 0, 1, 2 };
    const lpn_t after[] = { 1, 2, 3, 4 };

    fixture_init(&f, 4);
    f.ssd.dram_buffer.degree = 2;
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 2, 0);
    head = QTAILQ_FIRST(&f.set.queue);

    femu_nand_stats_reset(&f.stats);
    assert_counts(&f, 0, 0);
    s = femu_nand_stats_snapshot(&f.stats);
    g_assert_cmpuint(s.generation, ==, 1);
    g_assert_true(QTAILQ_FIRST(&f.set.queue) == head);
    assert_order(&f, before, G_N_ELEMENTS(before));

    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 0, 2);
    assert_order(&f, before, G_N_ELEMENTS(before));
    access_page(&f, 3, INSERT_NO_PREFETCH);
    access_page(&f, 4, INSERT_NO_PREFETCH);
    g_assert_null(buffer_lookup_entry(&f.ssd.dram_buffer, 0));
    assert_order(&f, after, G_N_ELEMENTS(after));
    fixture_destroy(&f);
}

static struct buffer_entry *rejected_entry;

static int reject_candidate_one(struct buffer *b, struct buffer_entry *entry)
{
    if (entry->lpn == 1) {
        g_assert_null(rejected_entry);
        rejected_entry = entry;
        return -1;
    }
    return fifo_insert_entry(b, entry);
}

static void test_failed_insert_is_not_counted(void)
{
    Fixture f;
    const lpn_t expected[] = { 0, 2 };

    fixture_init(&f, 8);
    f.ssd.dram_buffer.degree = 2;
    f.ssd.dram_buffer.ops.insert_entry = reject_candidate_one;
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 1, 0);
    assert_order(&f, expected, G_N_ELEMENTS(expected));
    g_assert_null(buffer_lookup_entry(&f.ssd.dram_buffer, 1));
    g_assert_nonnull(rejected_entry);
    g_free(rejected_entry);
    rejected_entry = NULL;
    fixture_destroy(&f);
}

static void test_ghost_metadata_is_not_resident(void)
{
    Fixture f;
    struct buffer_entry *ghost;

    fixture_init(&f, 8);
    f.ssd.dram_buffer.degree = 1;
    ghost = g_new0(struct buffer_entry, 1);
    ghost->lpn = 1;
    g_tree_insert(f.ssd.dram_buffer.ghost_tree, ghost, ghost);
    g_assert_null(buffer_lookup_entry(&f.ssd.dram_buffer, 1));
    /* Test the common lookup classification with FIFO, not S3FIFO eviction. */
    access_page(&f, 0, INSERT_PREFETCH);
    assert_counts(&f, 1, 0);
    g_assert_nonnull(buffer_lookup_entry(&f.ssd.dram_buffer, 1));
    fixture_destroy(&f);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/prefetch-counts/partial-all-resident",
                    test_partial_and_all_resident);
    g_test_add_func("/prefetch-counts/disabled-no-prefetch",
                    test_disabled_and_no_prefetch);
    g_test_add_func("/prefetch-counts/end-of-device", test_end_of_device);
    g_test_add_func("/prefetch-counts/readmission-event",
                    test_readmission_is_an_event);
    g_test_add_func("/prefetch-counts/per-candidate-residency",
                    test_residency_is_checked_per_candidate);
    g_test_add_func("/prefetch-counts/reset-preserves-fifo",
                    test_reset_preserves_cache_and_fifo);
    g_test_add_func("/prefetch-counts/failed-insert",
                    test_failed_insert_is_not_counted);
    g_test_add_func("/prefetch-counts/ghost-not-resident",
                    test_ghost_metadata_is_not_resident);
    return g_test_run();
}
