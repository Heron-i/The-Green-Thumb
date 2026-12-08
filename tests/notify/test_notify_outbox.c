/* Unit tests for the queue of texts waiting to go out
 * (src/notify/notify_outbox.c): queueing, order, cancelling, results.
 *
 * Purpose: every text the policy decides on passes through the outbox, so
 * it must send each one once, in order, one at a time, drop a problem text
 * the policy cancels before it goes out, and after a crash mid-send never
 * send that text again. The rules (notify_outbox.h): add queues a text due
 * at once (GT_ERR_FULL past 16); begin starts the waiting entry with the
 * lowest id that is due, and nothing while another is in flight; finish
 * SENT or PERMANENT removes it; cancel drops only a waiting entry of that
 * kind (and sensor); an entry left in flight is taken once as uncertain
 * and never resent. Run under make test / asan / memcheck. Implements
 * NOB-01 through NOB-07. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_outbox.h"

#define T0_US  (20000ull * 86400ull * 1000000ull)
#define SEC_US 1000000ull

/* A message of `kind` from `sensor_id`. */
static gt_notify_msg make_msg(gt_notify_kind kind, uint8_t sensor_id)
{
    return (gt_notify_msg){ .kind = kind, .sensor_id = sensor_id, .event_us = T0_US, .value = 1u };
}

/* Queue a message; returns its id (0 if refused). */
static uint32_t queue(gt_outbox *outbox, gt_notify_kind kind, uint8_t sensor_id, uint64_t now_us)
{
    gt_notify_msg msg = make_msg(kind, sensor_id);
    uint32_t id = 0;
    if (gt_outbox_add(outbox, &msg, now_us, &id) != GT_OK) {
        return 0;
    }
    return id;
}

/* Start the next send at now_us and return its id (0 if none started). */
static uint32_t start_next(gt_outbox *outbox, uint64_t now_us)
{
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    if (gt_outbox_begin(outbox, now_us, &entry) != GT_OUTBOX_STARTED) {
        return 0;
    }
    return entry.id;
}

/* ---- NOB-01: queue, start, send ----
 * A soil_dry text queued at T0 gets id 1 and starts at once: in flight,
 * attempt 1, a copy of the message. A second text waits while it is in
 * flight. SENT removes it; the second then starts. */
static void test_nob01_queue_start_send(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);

    CHECK_EQ(queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US), 1u);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US, &entry), GT_OUTBOX_STARTED);
    CHECK_EQ(entry.id, 1u);
    CHECK_EQ(entry.attempts, 1u);
    CHECK_EQ(entry.state, GT_OUTBOX_IN_FLIGHT);
    CHECK_EQ(entry.msg.kind, GT_NOTIFY_SOIL_DRY);
    CHECK_EQ(entry.created_us, T0_US);

    CHECK_EQ(queue(&outbox, GT_NOTIFY_WATERED, GT_SENSOR_SOIL, T0_US + SEC_US), 2u);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US + SEC_US, &entry), GT_OUTBOX_IDLE);
    CHECK_EQ(gt_outbox_finish(&outbox, 1u, GT_OUTBOX_RESULT_SENT, T0_US + 2u * SEC_US, &entry),
             GT_OUTBOX_SENT);
    CHECK_EQ(gt_outbox_count(&outbox), 1u);
    CHECK_EQ(start_next(&outbox, T0_US + 2u * SEC_US), 2u);
    CHECK_EQ(outbox.queued, 2u);
    CHECK_EQ(outbox.sent, 1u);
}

/* ---- NOB-02: texts go out in queue order, not slot order ----
 * Ids 1 and 2 queued; 1 sent frees slot 0; id 3 takes slot 0. The next
 * send is 2, then 3. */
static void test_nob02_queue_order(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);

    queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US);
    queue(&outbox, GT_NOTIFY_LOW_LIGHT, GT_SENSOR_LIGHT, T0_US);
    CHECK_EQ(start_next(&outbox, T0_US), 1u);
    gt_outbox_finish(&outbox, 1u, GT_OUTBOX_RESULT_SENT, T0_US, NULL);
    CHECK_EQ(queue(&outbox, GT_NOTIFY_WATERED, GT_SENSOR_SOIL, T0_US), 3u);
    CHECK_EQ(outbox.entries[0].id, 3u);

    CHECK_EQ(start_next(&outbox, T0_US), 2u);
    gt_outbox_finish(&outbox, 2u, GT_OUTBOX_RESULT_SENT, T0_US, NULL);
    CHECK_EQ(start_next(&outbox, T0_US), 3u);
}

/* ---- NOB-03: a full outbox refuses and counts ----
 * 16 texts queue; the 17th is GT_ERR_FULL and counted; nothing was lost
 * from the 16. */
static void test_nob03_full_refuses(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    gt_notify_msg msg = make_msg(GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL);

    /* Invariant: queued_count texts are queued, all accepted. */
    for (uint32_t queued_count = 0; queued_count < GT_OUTBOX_MAX; queued_count++) {
        CHECK_EQ(gt_outbox_add(&outbox, &msg, T0_US, NULL), GT_OK);
    }
    CHECK_EQ(gt_outbox_add(&outbox, &msg, T0_US, NULL), GT_ERR_FULL);

    CHECK_EQ(outbox.refused_full, 1u);
    CHECK_EQ(outbox.queued, GT_OUTBOX_MAX);
    CHECK_EQ(gt_outbox_count(&outbox), GT_OUTBOX_MAX);
}

/* ---- NOB-04: cancel drops only a waiting text of that kind ----
 * Queued: soil_dry, light offline, soil offline. Cancel soil_dry
 * (whatever sensor is named): 1. Cancel offline for the soil sensor: 1,
 * and the light one stays. Cancel soil_wet (none queued): 0. Once the
 * light offline text is in flight, cancelling it is 0 and it stays. */
static void test_nob04_cancel_waiting_only(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);

    queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US);
    queue(&outbox, GT_NOTIFY_SENSOR_OFFLINE, GT_SENSOR_LIGHT, T0_US);
    queue(&outbox, GT_NOTIFY_SENSOR_OFFLINE, GT_SENSOR_SOIL, T0_US);

    CHECK_EQ(gt_outbox_cancel(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_ALL), 1);
    CHECK_EQ(gt_outbox_cancel(&outbox, GT_NOTIFY_SENSOR_OFFLINE, GT_SENSOR_SOIL), 1);
    CHECK_EQ(gt_outbox_cancel(&outbox, GT_NOTIFY_SENSOR_OFFLINE, GT_SENSOR_SOIL), 0);
    CHECK_EQ(gt_outbox_cancel(&outbox, GT_NOTIFY_SOIL_WET, GT_SENSOR_SOIL), 0);
    CHECK_EQ(gt_outbox_count(&outbox), 1u);
    CHECK_EQ(outbox.cancelled, 2u);

    CHECK_EQ(start_next(&outbox, T0_US), 2u);
    CHECK_EQ(gt_outbox_cancel(&outbox, GT_NOTIFY_SENSOR_OFFLINE, GT_SENSOR_LIGHT), 0);
    CHECK_EQ(gt_outbox_count(&outbox), 1u);
}

/* ---- NOB-05: a permanent failure drops the text, no retry ---- */
static void test_nob05_permanent_drops(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);

    queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US);
    CHECK_EQ(start_next(&outbox, T0_US), 1u);
    CHECK_EQ(gt_outbox_finish(&outbox, 1u, GT_OUTBOX_RESULT_PERMANENT, T0_US, NULL),
             GT_OUTBOX_DROPPED);

    CHECK_EQ(gt_outbox_count(&outbox), 0u);
    CHECK_EQ(outbox.dropped, 1u);
    CHECK_EQ(start_next(&outbox, T0_US + 3600u * SEC_US), 0u);
}

/* ---- NOB-06: a text in flight at a crash is uncertain, never resent ----
 * Text 1 in flight and text 2 waiting are "saved" (the outbox copied as a
 * restart would load it). take_uncertain gives text 1 once, then 0. Next
 * begin starts text 2; text 1 is never started again. */
static void test_nob06_in_flight_at_crash(void)
{
    static gt_outbox outbox, restarted;
    gt_outbox_init(&outbox);
    queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US);
    queue(&outbox, GT_NOTIFY_WATERED, GT_SENSOR_SOIL, T0_US);
    CHECK_EQ(start_next(&outbox, T0_US), 1u);

    gt_outbox_init(&restarted);
    memcpy(restarted.entries, outbox.entries, sizeof restarted.entries);
    restarted.next_id = outbox.next_id;

    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    CHECK_EQ(gt_outbox_take_uncertain(&restarted, &entry), 1);
    CHECK_EQ(entry.id, 1u);
    CHECK_EQ(entry.msg.kind, GT_NOTIFY_SOIL_DRY);
    CHECK_EQ(gt_outbox_take_uncertain(&restarted, &entry), 0);
    CHECK_EQ(restarted.uncertain, 1u);

    CHECK_EQ(start_next(&restarted, T0_US + SEC_US), 2u);
    gt_outbox_finish(&restarted, 2u, GT_OUTBOX_RESULT_SENT, T0_US + SEC_US, NULL);
    CHECK_EQ(start_next(&restarted, T0_US + 3600u * SEC_US), 0u);
    CHECK_EQ(queue(&restarted, GT_NOTIFY_TEST, GT_SENSOR_ALL, T0_US), 3u);
}

/* ---- NOB-07: bad arguments ----
 * add: NULL outbox or msg, or a kind past the last, is GT_ERR_INVAL.
 * finish: an unknown id, or a waiting (not in flight) one, is UNKNOWN and
 * changes nothing. NULLs elsewhere: IDLE, 0, or nothing. */
static void test_nob07_bad_args(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    gt_notify_msg msg = make_msg(GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL);
    gt_notify_msg bad_kind = make_msg(GT_NOTIFY_KIND_COUNT, GT_SENSOR_SOIL);
    gt_outbox_entry entry;

    CHECK_EQ(gt_outbox_add(NULL, &msg, T0_US, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_outbox_add(&outbox, NULL, T0_US, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_outbox_add(&outbox, &bad_kind, T0_US, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_outbox_count(&outbox), 0u);

    queue(&outbox, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, T0_US);
    CHECK_EQ(gt_outbox_finish(&outbox, 1u, GT_OUTBOX_RESULT_SENT, T0_US, NULL), GT_OUTBOX_UNKNOWN);
    CHECK_EQ(gt_outbox_finish(&outbox, 42u, GT_OUTBOX_RESULT_SENT, T0_US, NULL), GT_OUTBOX_UNKNOWN);
    CHECK_EQ(gt_outbox_count(&outbox), 1u);
    CHECK_EQ(outbox.sent, 0u);

    gt_outbox_init(NULL);
    CHECK_EQ(gt_outbox_begin(NULL, T0_US, &entry), GT_OUTBOX_IDLE);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US, NULL), GT_OUTBOX_IDLE);
    CHECK_EQ(gt_outbox_finish(NULL, 1u, GT_OUTBOX_RESULT_SENT, T0_US, NULL), GT_OUTBOX_UNKNOWN);
    CHECK_EQ(gt_outbox_cancel(NULL, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL), 0);
    CHECK_EQ(gt_outbox_take_uncertain(NULL, &entry), 0);
    CHECK_EQ(gt_outbox_take_uncertain(&outbox, NULL), 0);
    CHECK_EQ(gt_outbox_count(NULL), 0u);
}

static const test_case_t tests[] = {
    { "NOB-01", "queue, start, send",                       test_nob01_queue_start_send },
    { "NOB-02", "texts go out in queue order",              test_nob02_queue_order },
    { "NOB-03", "a full outbox refuses and counts",         test_nob03_full_refuses },
    { "NOB-04", "cancel drops only a waiting text",         test_nob04_cancel_waiting_only },
    { "NOB-05", "permanent failure drops, no retry",        test_nob05_permanent_drops },
    { "NOB-06", "in flight at a crash: uncertain, not resent", test_nob06_in_flight_at_crash },
    { "NOB-07", "bad arguments",                            test_nob07_bad_args },
};

int main(void)
{
    return RUN_TESTS(tests);
}
