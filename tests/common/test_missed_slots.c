/* Unit tests for the skipped-slot tracker (src/common/missed_slots.c):
 * gt_missed_init, gt_missed_add and gt_missed_take_gap.
 *
 * Purpose: prove the PF-24 rule the sensor loops build on: every slot a
 * sensor skips (failed read, offline, overrun) is counted, and the next
 * good reading is preceded by exactly one GAP message covering all of them,
 * starting at the counter the first skipped slot gets and stamped with the
 * time it was due. Pure logic: no clock, no sockets. Run under make test /
 * asan / memcheck. Implements MSL-01 through MSL-07.
 *
 * What these tests cannot prove: that the loops add every kind of skipped
 * slot and send the GAP before the DATA. That is LLP (light) and SLS / SLH
 * (soil). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "missed_slots.h"

/* A message filled with a pattern, to show a call left it untouched. */
static gt_msg untouched_message(void)
{
    gt_msg message;
    memset(&message, 0x5A, sizeof message);
    return message;
}

/* ---- MSL-01: a new tracker has no GAP to take ---- */
static void test_msl01_new_tracker_empty(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_msg gap = untouched_message();
    const gt_msg pattern = untouched_message();

    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 0);
    CHECK(memcmp(&gap, &pattern, sizeof gap) == 0);
}

/* ---- MSL-02: one skipped slot gives a GAP of 1 ----
 * The slot due at 3000 ms was skipped while the loop's next counter was
 * 12, so the GAP is {GAP, light, counter 12, read_ms 3000, count 1}. */
static void test_msl02_one_slot_gap(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, 1, 3000);
    gt_msg gap;

    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 12, &gap), 1);
    CHECK_EQ(gap.type, GT_MSG_GAP);
    CHECK_EQ(gap.sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(gap.counter, 12);
    CHECK_EQ(gap.read_ms, 3000);
    CHECK_EQ(gap.value, 1);
}

/* ---- MSL-03: several adds sum, the first time is kept ----
 * An offline spell: one failed read at 1000, then 4 slots skipped from
 * 2000 (offline, no probe), then an overrun of 3 from 6000. One GAP of 8
 * starting at 1000 covers them all. */
static void test_msl03_adds_sum_first_time_kept(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, 1, 1000);
    gt_missed_add(&missed, 4, 2000);
    gt_missed_add(&missed, 3, 6000);
    gt_msg gap;

    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_SOIL, 40, &gap), 1);
    CHECK_EQ(gap.sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(gap.counter, 40);
    CHECK_EQ(gap.read_ms, 1000);
    CHECK_EQ(gap.value, 8);
}

/* ---- MSL-04: taking clears; the next spell starts fresh ----
 * After a take there is nothing left, so a second take returns 0. A new
 * skip after that gets its own first time, not the old one. */
static void test_msl04_take_clears(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, 2, 1000);
    gt_msg gap;
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 1);

    gt_msg second = untouched_message();
    const gt_msg pattern = untouched_message();
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 3, &second), 0);
    CHECK(memcmp(&second, &pattern, sizeof second) == 0);

    gt_missed_add(&missed, 1, 9000);
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 3, &gap), 1);
    CHECK_EQ(gap.read_ms, 9000);
    CHECK_EQ(gap.value, 1);
}

/* ---- MSL-05: adding 0 slots changes nothing ----
 * An overrun check that found no slot missed may still call add; it must
 * neither start a GAP nor move the first time of one already pending. */
static void test_msl05_add_zero_no_change(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, 0, 500);
    gt_msg gap = untouched_message();
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 0);

    gt_missed_add(&missed, 0, 700);
    gt_missed_add(&missed, 2, 1000);
    gt_missed_add(&missed, 0, 1500);
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 1);
    CHECK_EQ(gap.read_ms, 1000);
    CHECK_EQ(gap.value, 2);
}

/* ---- MSL-06: times cut to 32 bits, count stops at max ----
 * first_ms is cut to 32 bits like read_ms (2^32 + 25 gives 25). A count
 * that would pass UINT32_MAX stops there rather than wrapping round to a
 * small GAP that would hide most of the loss. */
static void test_msl06_cut_time_and_capped_count(void)
{
    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, UINT32_MAX - 1u, (1ull << 32) + 25u);
    gt_missed_add(&missed, 5, (1ull << 32) + 30u);
    gt_msg gap;

    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 1);
    CHECK_EQ(gap.read_ms, 25);
    CHECK_EQ(gap.value, UINT32_MAX);
}

/* ---- MSL-07: NULL arguments are safe ----
 * init and add do nothing with NULL; take returns 0 for a NULL tracker or
 * output, and a NULL output leaves the pending slots in place. */
static void test_msl07_null_args(void)
{
    gt_missed_init(NULL);
    gt_missed_add(NULL, 3, 100);
    gt_msg gap;
    CHECK_EQ(gt_missed_take_gap(NULL, GT_SENSOR_LIGHT, 0, &gap), 0);

    gt_missed_slots missed;
    gt_missed_init(&missed);
    gt_missed_add(&missed, 3, 100);
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, NULL), 0);
    CHECK_EQ(gt_missed_take_gap(&missed, GT_SENSOR_LIGHT, 0, &gap), 1);
    CHECK_EQ(gap.value, 3);
}

static const test_case_t tests[] = {
    {"MSL-01", "a new tracker has no GAP to take", test_msl01_new_tracker_empty},
    {"MSL-02", "one skipped slot gives a GAP of 1", test_msl02_one_slot_gap},
    {"MSL-03", "several adds sum, the first time is kept", test_msl03_adds_sum_first_time_kept},
    {"MSL-04", "taking clears; the next spell starts fresh", test_msl04_take_clears},
    {"MSL-05", "adding 0 slots changes nothing", test_msl05_add_zero_no_change},
    {"MSL-06", "times cut to 32 bits, count stops at max", test_msl06_cut_time_and_capped_count},
    {"MSL-07", "NULL arguments are safe", test_msl07_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
