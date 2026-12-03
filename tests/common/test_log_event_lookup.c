/* Unit tests for the shared flag -> log event lookup (src/common/gt_log.c):
 * gt_log_event_lookup.
 *
 * Purpose: hub, hub_sender and storage each keep a table of one row per
 * event flag and describe a flag by searching it. This proves the one
 * shared search returns the matching row (reason included), and rejects a
 * NULL out, an empty table and an unknown flag without touching *out.
 * Pure lookup: tests use a small made-up table, not any process's real one
 * (HEV and SEV pin those). Run under make test / asan / memcheck.
 * Implements LEL-01 through LEL-03.
 *
 * What these tests cannot prove: that each process's table holds the
 * DESIGN.md names (HEV and SEV do). */
#include <string.h>

#include "check.h"
#include "gt_log.h"

/* Two made-up flags, one with a reason and one without. */
#define SAMPLE_FLAG_PLAIN  0x1u
#define SAMPLE_FLAG_REASON 0x2u

static const gt_log_event_row SAMPLE_TABLE[] = {
    { SAMPLE_FLAG_PLAIN,  { "sample_plain",  GT_LOG_INFO,  NULL } },
    { SAMPLE_FLAG_REASON, { "sample_reason", GT_LOG_ERROR, "sample_cause" } },
};
#define SAMPLE_ROW_COUNT (sizeof SAMPLE_TABLE / sizeof SAMPLE_TABLE[0])

/* ---- LEL-01: a known flag returns its whole row ----
 * Both rows, so the reason is copied when set and NULL when not. */
static void test_lel01_known_flag_returns_row(void)
{
    gt_log_event event = { NULL, GT_LOG_DEBUG, NULL };

    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT, SAMPLE_FLAG_PLAIN, &event),
             GT_OK);
    CHECK(event.name != NULL && strcmp(event.name, "sample_plain") == 0);
    CHECK_EQ(event.level, GT_LOG_INFO);
    CHECK(event.reason == NULL);

    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT, SAMPLE_FLAG_REASON, &event),
             GT_OK);
    CHECK(event.name != NULL && strcmp(event.name, "sample_reason") == 0);
    CHECK_EQ(event.level, GT_LOG_ERROR);
    CHECK(event.reason != NULL && strcmp(event.reason, "sample_cause") == 0);
}

/* ---- LEL-02: a NULL out is rejected ---- */
static void test_lel02_null_out_rejected(void)
{
    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT, SAMPLE_FLAG_PLAIN, NULL),
             GT_ERR_INVAL);
}

/* ---- LEL-03: no match leaves *out untouched ----
 * An empty table (row_count 0), 0, an unknown bit and two bits at once
 * all find no row; *out keeps its old value each time. */
static void test_lel03_no_match_leaves_out(void)
{
    gt_log_event event = { "untouched", GT_LOG_WARN, "untouched_reason" };

    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, 0, SAMPLE_FLAG_PLAIN, &event), GT_ERR_INVAL);
    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT, 0, &event), GT_ERR_INVAL);
    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT, 0x4u, &event), GT_ERR_INVAL);
    CHECK_EQ(gt_log_event_lookup(SAMPLE_TABLE, SAMPLE_ROW_COUNT,
                                 SAMPLE_FLAG_PLAIN | SAMPLE_FLAG_REASON, &event),
             GT_ERR_INVAL);
    CHECK(strcmp(event.name, "untouched") == 0);
    CHECK_EQ(event.level, GT_LOG_WARN);
    CHECK(strcmp(event.reason, "untouched_reason") == 0);
}

static const test_case_t tests[] = {
    {"LEL-01", "a known flag returns its whole row", test_lel01_known_flag_returns_row},
    {"LEL-02", "a NULL out is rejected", test_lel02_null_out_rejected},
    {"LEL-03", "no match leaves *out untouched", test_lel03_no_match_leaves_out},
};

int main(void)
{
    return RUN_TESTS(tests);
}
