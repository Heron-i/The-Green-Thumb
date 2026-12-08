/* Unit tests for the supervisor's event -> log line wording
 * (src/supervisor/supervisor_log.c): gt_sup_event_name, gt_sup_event_level,
 * gt_sup_child_name and gt_sup_event_fields.
 *
 * Purpose: prove every supervisor event becomes the log line DESIGN.md's
 * Failure-mode table and supervisor.h's table promise, because the soak
 * report and Lucas's fault-isolation tests (SoakTargets.md C4) count and
 * match these lines: the event names, the levels (a clean shutdown must
 * log no WARN child_exit), the cause of each exit, and every key=value
 * field. A buffer too small never yields a cut-off line. Pure string
 * building: no processes or sockets. Run under make test / asan /
 * memcheck. Implements SLG-01 through SLG-07.
 *
 * What these tests cannot prove: that supervisor_main prints these lines
 * for real events (the WSL end-to-end run, step E8, and the Pi, E10). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "supervisor.h"

/* ---- SLG-01: every event kind has its DESIGN.md name ----
 * The names are what the soak report greps for, so each is pinned here.
 * Both kinds of failed start share child_start_failed; a kind outside
 * the enum is "unknown_event", never NULL. */
static void test_slg01_event_names(void)
{
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_START), "child_start") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_SPAWN_ERROR), "child_start_failed") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_EXIT), "child_exit") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_START_FAILED), "child_start_failed") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_TIMEOUT), "heartbeat_timeout") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_STALLED), "heartbeat_stalled") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_DEGRADED), "child_degraded") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_UNKILLABLE), "child_unkillable") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_STOP), "child_stop") == 0);
    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_KILL_FORCED), "child_kill_forced") == 0);
    CHECK(strcmp(gt_sup_event_name((gt_sup_event_kind)99), "unknown_event") == 0);
}

/* Room for any supervisor event's fields (they are well under 128). */
#define FIELDS_MAX 128

/* 1 if gt_sup_event_fields turns `event` into exactly `expected`. */
static int fields_are(const gt_sup_event *event, const char *expected)
{
    char fields[FIELDS_MAX];
    if (gt_sup_event_fields(event, fields, sizeof fields) != GT_OK) {
        return 0;
    }
    return strcmp(fields, expected) == 0;
}

/* ---- SLG-02: START names the child and its pid ----
 * Child ids become their names (storage, hub, light, soil, notify; anything else
 * "unknown"), so the log reads child=hub, not child=2. */
static void test_slg02_start_fields(void)
{
    const gt_sup_event start = { .kind = GT_SUP_EV_START, .child_id = GT_CHILD_HUB, .pid = 1001 };

    CHECK(fields_are(&start, "child=hub pid=1001"));
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_STORAGE), "storage") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_HUB), "hub") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_LIGHT), "light") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_SOIL), "soil") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_NOTIFY), "notify") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_WEB), "web") == 0);
    CHECK(strcmp(gt_sup_child_name(0), "unknown") == 0);
    CHECK(strcmp(gt_sup_child_name(GT_CHILD_COUNT + 1), "unknown") == 0);
}

/* ---- SLG-03: EXIT says why the child ended ----
 * Four exits of the hub (pid 1001): a crash with code 1; a SIGKILL the
 * supervisor sent for a hang; a SIGKILL from outside (OOM killer); and an
 * exit during shutdown (value 0: no restart). Each line has the code,
 * signal, cause and the wait until the restart. */
static void test_slg03_exit_cause(void)
{
    const gt_sup_event crash = { .kind = GT_SUP_EV_EXIT, .child_id = GT_CHILD_HUB, .pid = 1001,
                                 .exit_code = 1, .signal_number = 0, .value = 1000 };
    const gt_sup_event hung = { .kind = GT_SUP_EV_EXIT, .child_id = GT_CHILD_HUB, .pid = 1001,
                                .signal_number = 9, .killed_by_supervisor = 1, .value = 2000 };
    const gt_sup_event outside = { .kind = GT_SUP_EV_EXIT, .child_id = GT_CHILD_HUB, .pid = 1001,
                                   .signal_number = 9, .value = 1000 };
    const gt_sup_event shutdown = { .kind = GT_SUP_EV_EXIT, .child_id = GT_CHILD_HUB, .pid = 1001,
                                    .signal_number = 15, .value = 0 };

    CHECK(fields_are(&crash,
                     "child=hub pid=1001 code=1 signal=0 cause=crash restart_in_ms=1000"));
    CHECK(fields_are(&hung,
                     "child=hub pid=1001 code=0 signal=9 cause=supervisor restart_in_ms=2000"));
    CHECK(fields_are(&outside,
                     "child=hub pid=1001 code=0 signal=9 cause=external restart_in_ms=1000"));
    CHECK(fields_are(&shutdown,
                     "child=hub pid=1001 code=0 signal=15 cause=shutdown restart_in_ms=0"));
}

/* ---- SLG-04: each other kind puts value under its own key ----
 * An event's `value` means something different per kind (supervisor.h);
 * the key in the log line says which: retry_in_ms, progress, stall_ms,
 * failures, since_kill_ms or since_term_ms. START_FAILED and STOP carry
 * only the child and pid. */
static void test_slg04_value_keys(void)
{
    const gt_sup_event spawn_error = { .kind = GT_SUP_EV_SPAWN_ERROR, .child_id = GT_CHILD_LIGHT,
                                       .value = 2000 };
    const gt_sup_event failed_start = { .kind = GT_SUP_EV_START_FAILED,
                                        .child_id = GT_CHILD_LIGHT, .pid = 1002 };
    const gt_sup_event timeout = { .kind = GT_SUP_EV_TIMEOUT, .child_id = GT_CHILD_HUB,
                                   .pid = 1001, .value = 57 };
    const gt_sup_event stalled = { .kind = GT_SUP_EV_STALLED, .child_id = GT_CHILD_STORAGE,
                                   .pid = 1000, .value = 30001 };
    const gt_sup_event degraded = { .kind = GT_SUP_EV_DEGRADED, .child_id = GT_CHILD_SOIL,
                                    .value = 10 };
    const gt_sup_event unkillable = { .kind = GT_SUP_EV_UNKILLABLE, .child_id = GT_CHILD_STORAGE,
                                      .pid = 1000, .value = 5000 };
    const gt_sup_event stop = { .kind = GT_SUP_EV_STOP, .child_id = GT_CHILD_SOIL, .pid = 1003 };
    const gt_sup_event forced = { .kind = GT_SUP_EV_KILL_FORCED, .child_id = GT_CHILD_SOIL,
                                  .pid = 1003, .value = 5000 };

    CHECK(fields_are(&spawn_error, "child=light reason=spawn retry_in_ms=2000"));
    CHECK(fields_are(&failed_start, "child=light pid=1002"));
    CHECK(fields_are(&timeout, "child=hub pid=1001 progress=57"));
    CHECK(fields_are(&stalled, "child=storage pid=1000 stall_ms=30001"));
    CHECK(fields_are(&degraded, "child=soil failures=10"));
    CHECK(fields_are(&unkillable, "child=storage pid=1000 since_kill_ms=5000"));
    CHECK(fields_are(&stop, "child=soil pid=1003"));
    CHECK(fields_are(&forced, "child=soil pid=1003 since_term_ms=5000"));
}

/* The level of an event of `kind` with `value` (all else zero). */
static gt_log_level level_of(gt_sup_event_kind kind, uint32_t value)
{
    const gt_sup_event event = { .kind = kind, .child_id = GT_CHILD_HUB, .pid = 1001,
                                 .value = value };
    return gt_sup_event_level(&event);
}

/* ---- SLG-05: levels match how bad the event is ----
 * Normal life is INFO (a start, a shutdown stop, and an exit during
 * shutdown, so a clean soak ends with no WARN child_exit). A failure the
 * supervisor handles is WARN. Needing a person is ERROR: a child stuck
 * failing (degraded) or one that won't die (unkillable). NULL is ERROR. */
static void test_slg05_levels(void)
{
    CHECK_EQ(level_of(GT_SUP_EV_START, 0), GT_LOG_INFO);
    CHECK_EQ(level_of(GT_SUP_EV_STOP, 0), GT_LOG_INFO);
    CHECK_EQ(level_of(GT_SUP_EV_EXIT, 0), GT_LOG_INFO);       /* during shutdown */
    CHECK_EQ(level_of(GT_SUP_EV_EXIT, 1000), GT_LOG_WARN);    /* a failure */
    CHECK_EQ(level_of(GT_SUP_EV_SPAWN_ERROR, 1000), GT_LOG_WARN);
    CHECK_EQ(level_of(GT_SUP_EV_START_FAILED, 0), GT_LOG_WARN);
    CHECK_EQ(level_of(GT_SUP_EV_TIMEOUT, 1), GT_LOG_WARN);
    CHECK_EQ(level_of(GT_SUP_EV_STALLED, 30001), GT_LOG_WARN);
    CHECK_EQ(level_of(GT_SUP_EV_KILL_FORCED, 5000), GT_LOG_WARN);
    CHECK_EQ(level_of(GT_SUP_EV_DEGRADED, 10), GT_LOG_ERROR);
    CHECK_EQ(level_of(GT_SUP_EV_UNKILLABLE, 5000), GT_LOG_ERROR);
    CHECK_EQ(gt_sup_event_level(NULL), GT_LOG_ERROR);
}

/* ---- SLG-06: too small a buffer writes nothing ----
 * "child=hub pid=1001" needs 19 bytes with its '\0'. With 18 the call is
 * GT_ERR_INVAL and the buffer keeps its old contents: a cut-off line is
 * never logged. NULL event or buffer, or size 0, are GT_ERR_INVAL too. */
static void test_slg06_small_buffer_untouched(void)
{
    const gt_sup_event start = { .kind = GT_SUP_EV_START, .child_id = GT_CHILD_HUB, .pid = 1001 };
    char exact[19];
    char short_by_one[18];
    memset(short_by_one, 'x', sizeof short_by_one);

    CHECK_EQ(gt_sup_event_fields(&start, exact, sizeof exact), GT_OK);
    CHECK_EQ(gt_sup_event_fields(&start, short_by_one, sizeof short_by_one), GT_ERR_INVAL);
    for (size_t byte_index = 0; byte_index < sizeof short_by_one; byte_index++) {
        CHECK_EQ(short_by_one[byte_index], 'x');
    }
    CHECK_EQ(gt_sup_event_fields(NULL, exact, sizeof exact), GT_ERR_INVAL);
    CHECK_EQ(gt_sup_event_fields(&start, NULL, sizeof exact), GT_ERR_INVAL);
    CHECK_EQ(gt_sup_event_fields(&start, exact, 0), GT_ERR_INVAL);
}

/* ---- SLG-07: READY logs child_ready at INFO ----
 * The fault-isolation script (SoakTargets.md C4) times a restart from
 * the kill to this line, so its name and keys are pinned: a hub (pid
 * 1001) whose first beat came 250 ms after its fork. A child starting
 * is normal life, so INFO. */
static void test_slg07_ready_line(void)
{
    const gt_sup_event ready = { .kind = GT_SUP_EV_READY, .child_id = GT_CHILD_HUB, .pid = 1001,
                                 .value = 250 };

    CHECK(strcmp(gt_sup_event_name(GT_SUP_EV_READY), "child_ready") == 0);
    CHECK(fields_are(&ready, "child=hub pid=1001 since_start_ms=250"));
    CHECK_EQ(gt_sup_event_level(&ready), GT_LOG_INFO);
}

static const test_case_t tests[] = {
    {"SLG-01", "every event kind has its DESIGN.md name", test_slg01_event_names},
    {"SLG-02", "START names the child and its pid", test_slg02_start_fields},
    {"SLG-03", "EXIT says why the child ended", test_slg03_exit_cause},
    {"SLG-04", "each other kind puts value under its key", test_slg04_value_keys},
    {"SLG-05", "levels match how bad the event is", test_slg05_levels},
    {"SLG-06", "too small a buffer writes nothing", test_slg06_small_buffer_untouched},
    {"SLG-07", "READY logs child_ready at INFO", test_slg07_ready_line},
};

int main(void)
{
    return RUN_TESTS(tests);
}
