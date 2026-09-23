#include "qemu/osdep.h"

#include "hw/femu/cxlssd/cxl-pending-fill.h"
#include "hw/femu/cxlssd/cxl-request-lifetime.h"

static void test_duplicate_and_waiter_fifo(void)
{
    CylonCxlPendingTracker tracker;
    CylonCxlPendingFill *fill;
    CylonCxlPendingFill *duplicate;
    bool created;
    int waiter_a;
    int waiter_b;

    cylon_cxl_pending_tracker_init(&tracker);
    fill = cylon_cxl_pending_get_or_create(&tracker, 42, 1000, false,
                                            &created);
    g_assert_true(created);
    g_assert_nonnull(fill);
    g_assert_cmpuint(tracker.count, ==, 1);
    g_assert_cmpuint(tracker.peak, ==, 1);

    duplicate = cylon_cxl_pending_get_or_create(&tracker, 42, 2000, true,
                                                &created);
    g_assert_false(created);
    g_assert_true(duplicate == fill);
    g_assert_cmpuint(duplicate->ready_time_ns, ==, 1000);
    g_assert_cmpuint(tracker.count, ==, 1);

    cylon_cxl_pending_add_waiter(fill, &waiter_a);
    cylon_cxl_pending_add_waiter(fill, &waiter_b);
    g_assert_true(cylon_cxl_pending_pop_waiter(fill) == &waiter_a);
    g_assert_true(cylon_cxl_pending_pop_waiter(fill) == &waiter_b);
    g_assert_null(cylon_cxl_pending_pop_waiter(fill));

    g_assert_null(cylon_cxl_pending_pop_ready(&tracker, 999));
    g_assert_true(cylon_cxl_pending_lookup(&tracker, 42) == fill);
    g_assert_true(cylon_cxl_pending_pop_ready(&tracker, 1000) == fill);
    g_assert_null(cylon_cxl_pending_lookup(&tracker, 42));
    g_assert_cmpuint(tracker.count, ==, 0);

    cylon_cxl_pending_fill_free(fill);
    cylon_cxl_pending_tracker_destroy(&tracker);
}

static void test_completion_order_and_peak(void)
{
    CylonCxlPendingTracker tracker;
    CylonCxlPendingFill *fill;
    bool created;

    cylon_cxl_pending_tracker_init(&tracker);
    cylon_cxl_pending_get_or_create(&tracker, 30, 300, false, &created);
    g_assert_true(created);
    cylon_cxl_pending_get_or_create(&tracker, 20, 100, true, &created);
    g_assert_true(created);
    cylon_cxl_pending_get_or_create(&tracker, 10, 200, true, &created);
    g_assert_true(created);
    cylon_cxl_pending_get_or_create(&tracker, 5, 200, false, &created);
    g_assert_true(created);
    g_assert_cmpuint(tracker.peak, ==, 4);
    g_assert_cmpuint(tracker.prefetch_count, ==, 2);
    g_assert_cmpuint(cylon_cxl_pending_reset_peak(&tracker), ==, 4);
    g_assert_cmpuint(tracker.peak, ==, tracker.count);

    fill = cylon_cxl_pending_pop_ready(&tracker, 100);
    g_assert_cmpuint(fill->lpn, ==, 20);
    g_assert_true(fill->prefetch_origin);
    cylon_cxl_pending_fill_free(fill);
    g_assert_cmpuint(tracker.prefetch_count, ==, 1);
    fill = cylon_cxl_pending_pop_ready(&tracker, 200);
    g_assert_cmpuint(fill->lpn, ==, 5);
    cylon_cxl_pending_fill_free(fill);
    fill = cylon_cxl_pending_pop_ready(&tracker, 200);
    g_assert_cmpuint(fill->lpn, ==, 10);
    cylon_cxl_pending_fill_free(fill);
    g_assert_null(cylon_cxl_pending_pop_ready(&tracker, 299));
    fill = cylon_cxl_pending_pop_next(&tracker);
    g_assert_cmpuint(fill->lpn, ==, 30);
    cylon_cxl_pending_fill_free(fill);

    g_assert_cmpuint(tracker.count, ==, 0);
    g_assert_cmpuint(cylon_cxl_pending_reset_peak(&tracker), ==, 4);
    g_assert_cmpuint(tracker.peak, ==, 0);
    cylon_cxl_pending_tracker_destroy(&tracker);
}

typedef struct ExpectedFill {
    uint64_t lpn;
    uint64_t ready_time_ns;
} ExpectedFill;

static int expected_fill_compare(const void *left, const void *right)
{
    const ExpectedFill *a = left;
    const ExpectedFill *b = right;

    if (a->ready_time_ns != b->ready_time_ns) {
        return a->ready_time_ns < b->ready_time_ns ? -1 : 1;
    }
    return a->lpn < b->lpn ? -1 : a->lpn > b->lpn;
}

static void test_randomized_heap_order(void)
{
    enum { FILL_COUNT = 4096 };
    CylonCxlPendingTracker tracker;
    ExpectedFill *expected = g_new(ExpectedFill, FILL_COUNT);
    GRand *random = g_rand_new_with_seed(0xc7102026U);
    bool created;

    cylon_cxl_pending_tracker_init(&tracker);
    for (uint64_t lpn = 0; lpn < FILL_COUNT; ++lpn) {
        uint64_t ready_time_ns = g_rand_int_range(random, 0, 10000);

        expected[lpn] = (ExpectedFill) {
            .lpn = lpn,
            .ready_time_ns = ready_time_ns,
        };
        cylon_cxl_pending_get_or_create(&tracker, lpn, ready_time_ns,
                                        (lpn & 1) != 0, &created);
        g_assert_true(created);
    }
    g_assert_cmpuint(tracker.count, ==, FILL_COUNT);
    g_assert_cmpuint(tracker.peak, ==, FILL_COUNT);

    qsort(expected, FILL_COUNT, sizeof(*expected), expected_fill_compare);
    for (size_t index = 0; index < FILL_COUNT; ++index) {
        CylonCxlPendingFill *fill =
            cylon_cxl_pending_pop_next(&tracker);

        g_assert_nonnull(fill);
        g_assert_cmpuint(fill->ready_time_ns, ==,
                         expected[index].ready_time_ns);
        g_assert_cmpuint(fill->lpn, ==, expected[index].lpn);
        cylon_cxl_pending_fill_free(fill);
    }
    g_assert_cmpuint(tracker.count, ==, 0);
    cylon_cxl_pending_tracker_destroy(&tracker);
    g_rand_free(random);
    g_free(expected);
}

static void test_joined_request_lifetimes_retire_once_at_ready(void)
{
    CylonCxlPendingTracker tracker;
    CylonCxlPendingFill *fill;
    CylonCxlPendingFill *ready;
    CylonCxlRequestLifetime first;
    CylonCxlRequestLifetime second;
    CylonCxlRequestLifetime *waiter;
    bool created;
    unsigned int completed = 0;

    cylon_cxl_pending_tracker_init(&tracker);
    cylon_cxl_request_lifetime_init(&first, 1);
    cylon_cxl_request_lifetime_init(&second, 2);
    g_assert_true(cylon_cxl_request_mark_enqueued(&first));
    g_assert_true(cylon_cxl_request_mark_dequeued(&first));
    g_assert_true(cylon_cxl_request_mark_enqueued(&second));
    g_assert_true(cylon_cxl_request_mark_dequeued(&second));

    fill = cylon_cxl_pending_get_or_create(&tracker, 77, 10000, true,
                                            &created);
    g_assert_true(created);
    cylon_cxl_pending_add_waiter(fill, &first);
    g_assert_true(cylon_cxl_pending_get_or_create(&tracker, 77, 20000,
                                                   false, &created) == fill);
    g_assert_false(created);
    cylon_cxl_pending_add_waiter(fill, &second);

    g_assert_null(cylon_cxl_pending_pop_ready(&tracker, 9999));
    g_assert_cmpuint(cylon_cxl_request_state(&first), ==,
                     CYLON_CXL_REQ_DEQUEUED);
    g_assert_cmpuint(cylon_cxl_request_state(&second), ==,
                     CYLON_CXL_REQ_DEQUEUED);

    ready = cylon_cxl_pending_pop_ready(&tracker, 10000);
    g_assert_true(ready == fill);
    while ((waiter = cylon_cxl_pending_pop_waiter(ready))) {
        g_assert_true(cylon_cxl_request_complete(waiter, NULL, NULL));
        g_assert_false(cylon_cxl_request_complete(waiter, NULL, NULL));
        g_assert_false(cylon_cxl_request_put(waiter));
        completed++;
    }
    g_assert_cmpuint(completed, ==, 2);
    cylon_cxl_pending_fill_free(ready);

    g_assert_true(cylon_cxl_request_wait(&first));
    g_assert_true(cylon_cxl_request_wait(&second));
    g_assert_true(cylon_cxl_request_put(&first));
    g_assert_true(cylon_cxl_request_put(&second));
    cylon_cxl_pending_tracker_destroy(&tracker);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/femu/cxl-pending-fill/duplicate-and-waiter-fifo",
                    test_duplicate_and_waiter_fifo);
    g_test_add_func("/femu/cxl-pending-fill/completion-order-and-peak",
                    test_completion_order_and_peak);
    g_test_add_func("/femu/cxl-pending-fill/randomized-heap-order",
                    test_randomized_heap_order);
    g_test_add_func(
        "/femu/cxl-pending-fill/joined-request-lifetimes-retire-on-ready",
        test_joined_request_lifetimes_retire_once_at_ready);
    return g_test_run();
}
