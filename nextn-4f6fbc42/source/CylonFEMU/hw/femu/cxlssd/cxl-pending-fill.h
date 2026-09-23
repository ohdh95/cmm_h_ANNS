#ifndef CYLON_CXL_PENDING_FILL_H
#define CYLON_CXL_PENDING_FILL_H

#include "qemu/queue.h"

/*
 * A pending fill is owned exclusively by the single FEMU FTL thread.  The
 * page is intentionally absent from the resident buffer GTree until
 * ready_time_ns, so its SPTE remains MMIO while modeled NAND I/O is active.
 */
typedef struct CylonCxlPendingFill {
    uint64_t lpn;
    uint64_t ready_time_ns;
    bool dirty;
    bool prefetch_origin;
    bool demand_joined;
    bool slot_reserved;
    GQueue waiters;
    size_t heap_index;
} CylonCxlPendingFill;

typedef struct CylonCxlPendingTracker {
    GTree *by_lpn;
    GPtrArray *ready_heap;
    uint64_t count;
    uint64_t prefetch_count;
    uint64_t peak;
} CylonCxlPendingTracker;

void cylon_cxl_pending_tracker_init(CylonCxlPendingTracker *tracker);
void cylon_cxl_pending_tracker_destroy(CylonCxlPendingTracker *tracker);

CylonCxlPendingFill *cylon_cxl_pending_lookup(
    CylonCxlPendingTracker *tracker, uint64_t lpn);
CylonCxlPendingFill *cylon_cxl_pending_get_or_create(
    CylonCxlPendingTracker *tracker, uint64_t lpn, uint64_t ready_time_ns,
    bool prefetch_origin, bool *created);
CylonCxlPendingFill *cylon_cxl_pending_peek(
    CylonCxlPendingTracker *tracker);
CylonCxlPendingFill *cylon_cxl_pending_pop_ready(
    CylonCxlPendingTracker *tracker, uint64_t now_ns);
CylonCxlPendingFill *cylon_cxl_pending_pop_next(
    CylonCxlPendingTracker *tracker);
uint64_t cylon_cxl_pending_reset_peak(CylonCxlPendingTracker *tracker);

void cylon_cxl_pending_add_waiter(CylonCxlPendingFill *fill, void *waiter);
void *cylon_cxl_pending_pop_waiter(CylonCxlPendingFill *fill);
void cylon_cxl_pending_fill_free(CylonCxlPendingFill *fill);

#endif
