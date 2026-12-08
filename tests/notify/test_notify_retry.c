/* Unit tests for retrying failed sends and giving up
 * (src/notify/notify_outbox.c).
 *
 * Purpose: "retry failed messages with bounded timeouts and retries". The
 * Pi's Wi-Fi or the SMS provider can be down for minutes or hours; a text
 * should get through when it comes back, without hammering the provider
 * and without arriving a day late. The rules (notify_outbox.h): after a
 * failure that may work later, wait 1, 5, 15, 60 minutes, then every 60;
 * a text queued more than 24 h ago is given up (EXPIRED) instead of being
 * started, exactly 24 h is still tried; a retry waiting doesn't hold up a
 * newer text that is due; a wall clock that stepped backwards never holds
 * a retry back more than 60 minutes. Run under make test / asan /
 * memcheck. Implements NRT-01 through NRT-05. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_outbox.h"

#define T0_US   (20000ull * 86400ull * 1000000ull)
#define SEC_US  1000000ull
#define MIN_US  (60ull * SEC_US)
#define HOUR_US (60ull * MIN_US)

/* Queue a soil_dry text at now_us. */
static void queue_dry(gt_outbox *outbox, uint64_t now_us)
{
    gt_notify_msg msg = { .kind = GT_NOTIFY_SOIL_DRY, .sensor_id = GT_SENSOR_SOIL,
                          .event_us = now_us, .value = 380u, .value2 = 400u };
    CHECK_EQ(gt_outbox_add(outbox, &msg, now_us, NULL), GT_OK);
}

/* ---- NRT-01: the retry delays: 1, 5, 15, 60, then 60 min ---- */
static void test_nrt01_retry_delays(void)
{
    CHECK_EQ(gt_outbox_retry_delay_us(1u), 1u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(2u), 5u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(3u), 15u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(4u), 60u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(5u), 60u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(1000u), 60u * MIN_US);
    CHECK_EQ(gt_outbox_retry_delay_us(0u), 1u * MIN_US);
}

/* ---- NRT-02: a failed send waits its delay, then is tried again ----
 * Started at T0, fails (retry) 2 s later: RETRYING, due at T0 + 2 s +
 * 1 min. 1 us before that: IDLE. At it: STARTED, attempt 2. */
static void test_nrt02_retry_waits(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    queue_dry(&outbox, T0_US);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);

    CHECK_EQ(gt_outbox_begin(&outbox, T0_US, &entry), GT_OUTBOX_STARTED);
    uint64_t failed_us = T0_US + 2u * SEC_US;
    CHECK_EQ(gt_outbox_finish(&outbox, entry.id, GT_OUTBOX_RESULT_RETRY, failed_us, &entry),
             GT_OUTBOX_RETRYING);
    CHECK_EQ(entry.next_attempt_us, failed_us + MIN_US);
    CHECK_EQ(entry.state, GT_OUTBOX_WAITING);
    CHECK_EQ(outbox.retried, 1u);

    CHECK_EQ(gt_outbox_begin(&outbox, failed_us + MIN_US - 1u, &entry), GT_OUTBOX_IDLE);
    CHECK_EQ(gt_outbox_begin(&outbox, failed_us + MIN_US, &entry), GT_OUTBOX_STARTED);
    CHECK_EQ(entry.attempts, 2u);
}

/* ---- NRT-03: failing for good: 27 tries in 24 h, then given up ----
 * Every send fails (retry) the moment it starts, and the next begin is at
 * the due time. Tries at 0, 1, 6, 21, 81 min, then hourly to 1401 min:
 * 27 in all; the next due time is past 24 h, so begin says EXPIRED (a
 * copy of the text for the log) and the outbox is empty. */
static void test_nrt03_gives_up_after_a_day(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    queue_dry(&outbox, T0_US);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    uint64_t now_us = T0_US;
    uint32_t tries = 0;
    gt_outbox_event event = GT_OUTBOX_IDLE;

    /* Invariant: `tries` sends have started and failed; now_us is the next one's due time. */
    while ((event = gt_outbox_begin(&outbox, now_us, &entry)) == GT_OUTBOX_STARTED
           && tries < 100u) {
        tries++;
        gt_outbox_finish(&outbox, entry.id, GT_OUTBOX_RESULT_RETRY, now_us, &entry);
        now_us = entry.next_attempt_us;
    }

    CHECK_EQ(event, GT_OUTBOX_EXPIRED);
    CHECK_EQ(tries, 27u);
    CHECK_EQ(entry.msg.kind, GT_NOTIFY_SOIL_DRY);
    CHECK_EQ(entry.attempts, 27u);
    CHECK_EQ(outbox.gave_up, 1u);
    CHECK_EQ(gt_outbox_count(&outbox), 0u);
    CHECK_EQ(gt_outbox_begin(&outbox, now_us, &entry), GT_OUTBOX_IDLE);
}

/* ---- NRT-04: exactly 24 h old is still tried; a clock stepped back ----
 * Queued at T0 and first started at T0 + 24 h: STARTED. Failed: the next
 * try, at T0 + 25 h, is EXPIRED. A text queued at T0 + 1 day, with the
 * clock then stepped back to T0, starts at once (a due time more than
 * 60 min ahead is not waited for) and isn't expired. */
static void test_nrt04_day_edge_and_clock_back(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    queue_dry(&outbox, T0_US);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);

    CHECK_EQ(gt_outbox_begin(&outbox, T0_US + 24u * HOUR_US, &entry), GT_OUTBOX_STARTED);
    gt_outbox_finish(&outbox, entry.id, GT_OUTBOX_RESULT_RETRY, T0_US + 24u * HOUR_US, &entry);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US + 25u * HOUR_US, &entry), GT_OUTBOX_EXPIRED);

    queue_dry(&outbox, T0_US + 24u * HOUR_US);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US, &entry), GT_OUTBOX_STARTED);
    CHECK_EQ(gt_outbox_finish(&outbox, entry.id, GT_OUTBOX_RESULT_RETRY, T0_US, &entry),
             GT_OUTBOX_RETRYING);
    CHECK_EQ(entry.next_attempt_us, T0_US + MIN_US);
}

/* ---- NRT-05: a waiting retry doesn't hold up a newer text ----
 * Text 1 fails at T0 (due T0 + 1 min). Text 2 queued at T0 + 1 s starts
 * at once; after it is sent, text 1 starts at T0 + 1 min. */
static void test_nrt05_retry_does_not_block(void)
{
    static gt_outbox outbox;
    gt_outbox_init(&outbox);
    queue_dry(&outbox, T0_US);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);

    CHECK_EQ(gt_outbox_begin(&outbox, T0_US, &entry), GT_OUTBOX_STARTED);
    gt_outbox_finish(&outbox, entry.id, GT_OUTBOX_RESULT_RETRY, T0_US, NULL);
    queue_dry(&outbox, T0_US + SEC_US);
    CHECK_EQ(gt_outbox_begin(&outbox, T0_US + SEC_US, &entry), GT_OUTBOX_STARTED);
    CHECK_EQ(entry.id, 2u);
    gt_outbox_finish(&outbox, 2u, GT_OUTBOX_RESULT_SENT, T0_US + SEC_US, NULL);

    CHECK_EQ(gt_outbox_begin(&outbox, T0_US + MIN_US, &entry), GT_OUTBOX_STARTED);
    CHECK_EQ(entry.id, 1u);
    CHECK_EQ(entry.attempts, 2u);
}

static const test_case_t tests[] = {
    { "NRT-01", "retry delays: 1, 5, 15, 60, then 60 min",  test_nrt01_retry_delays },
    { "NRT-02", "failed send waits its delay, then retries", test_nrt02_retry_waits },
    { "NRT-03", "failing for good: 27 tries, then gave up", test_nrt03_gives_up_after_a_day },
    { "NRT-04", "24 h old still tried; clock stepped back", test_nrt04_day_edge_and_clock_back },
    { "NRT-05", "waiting retry doesn't hold up newer text", test_nrt05_retry_does_not_block },
};

int main(void)
{
    return RUN_TESTS(tests);
}
