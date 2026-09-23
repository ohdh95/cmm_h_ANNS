/* Compile the actual FTL, dropping unused VM setup paths at link time.
 * This tests model issue/attribution, not guest loads or KVM integration.
 */
#include "qemu/osdep.h"
#include "hw/femu/bbssd/ftl.c"

int64_t qemu_clock_get_ns(QEMUClockType type)
{
    return 1000;
}

typedef struct Fixture {
    struct ssd ssd;
    struct ssd_channel channel;
    struct nand_lun lun;
    struct ppa map[8];
    FemuNandStats stats;
} Fixture;

static void init(Fixture *f)
{
    memset(f, 0, sizeof(*f));
    femu_nand_stats_init(&f->stats);
    f->ssd.nand_stats = &f->stats;
    f->ssd.ch = &f->channel;
    f->channel.lun = &f->lun;
    f->ssd.maptbl = f->map;
    f->ssd.sp = (struct ssdparams) {
        .secsz = 512, .secs_per_pg = 8, .pgs_per_blk = 8, .blks_per_pl = 1,
        .pls_per_lun = 1, .luns_per_ch = 1, .nchs = 1, .tt_pgs = 8,
        .pg_rd_lat = 40000, .pg_wr_lat = 200000, .blk_er_lat = 2000000,
    };
    for (int i = 0; i < 8; i++) {
        f->map[i].g.pg = i;
    }
}

static void test_issue_classification(void)
{
    Fixture f;
    struct ppa ppa = { .ppa = 0 };
    struct nand_cmd cmd = { .type = USER_IO, .cmd = NAND_READ, .stime = 1000 };
    FemuNandSnapshot s;

    init(&f);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        ssd_advance_status(&f.ssd, &ppa, &cmd, i);
    }
    cmd.cmd = NAND_WRITE;
    ssd_advance_status(&f.ssd, &ppa, &cmd, FEMU_NAND_CXL_DEMAND_READ);
    ssd_advance_status(&f.ssd, &ppa, &cmd, FEMU_NAND_CXL_WRITE_FETCH);
    cmd.cmd = NAND_ERASE;
    ssd_advance_status(&f.ssd, &ppa, &cmd, FEMU_NAND_GC);
    s = femu_nand_stats_snapshot(&f.stats);
    for (int i = 0; i < FEMU_NAND_ORIGIN_COUNT; i++) {
        g_assert_cmpuint(s.reads[i], ==, 1);
    }
    g_assert_cmpuint(s.cxl_read_unmapped_programs, ==, 1);
    femu_nand_stats_destroy(&f.stats);
}

static void test_nvme_pages_and_unmapped(void)
{
    Fixture f;
    NvmeRequest req = { .slba = 0, .nlb = 16, .stime = 1000 };
    FemuNandSnapshot s;

    init(&f);
    g_assert_cmpuint(ssd_read(&f.ssd, &req), ==, 80000);
    s = femu_nand_stats_snapshot(&f.stats);
    g_assert_cmpuint(s.reads[FEMU_NAND_NVME_READ], ==, 2);
    g_assert_cmpuint(s.reads[FEMU_NAND_CXL_DEMAND_READ], ==, 0);
    f.map[0].ppa = UNMAPPED_PPA;
    femu_nand_stats_reset(&f.stats);
    ssd_read(&f.ssd, &req);
    s = femu_nand_stats_snapshot(&f.stats);
    g_assert_cmpuint(s.reads[FEMU_NAND_NVME_READ], ==, 1);
    femu_nand_stats_destroy(&f.stats);
}

static void test_reset_preserves_model(void)
{
    Fixture f;
    NvmeRequest req = { .slba = 0, .nlb = 8, .stime = 1000 };
    struct ssd old_ssd;
    struct nand_lun old_lun;
    struct ppa old_map[8];

    init(&f);
    ssd_read(&f.ssd, &req);
    f.ssd.dram_buffer.entry_cnt = 3;
    f.ssd.dram_buffer.policy = FIFO;
    f.ssd.dram_buffer.read_hit = 17; /* old counters are intentionally separate */
    old_ssd = f.ssd;
    old_lun = f.lun;
    memcpy(old_map, f.map, sizeof(old_map));
    femu_nand_stats_reset(&f.stats);
    g_assert_cmpmem(&old_ssd, sizeof(old_ssd), &f.ssd, sizeof(f.ssd));
    g_assert_cmpmem(&old_lun, sizeof(old_lun), &f.lun, sizeof(f.lun));
    g_assert_cmpmem(old_map, sizeof(old_map), f.map, sizeof(f.map));
    femu_nand_stats_destroy(&f.stats);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/nand-ftl/issue-classification", test_issue_classification);
    g_test_add_func("/nand-ftl/nvme-page-units", test_nvme_pages_and_unmapped);
    g_test_add_func("/nand-ftl/reset-preserves-model", test_reset_preserves_model);
    return g_test_run();
}
