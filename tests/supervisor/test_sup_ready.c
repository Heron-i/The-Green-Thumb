/* Unit tests for the supervisor's child_ready report
 * (src/supervisor/supervisor_ready.c): gt_sup_take_ready.
 *
 * Purpose: the fault-isolation tests (SoakTargets.md C4) time a restart
 * from the kill to the new child's FIRST heartbeat (DESIGN.md, Fault
 * isolation and restart: "p99 < 2 s from kill to first heartbeat"). These
 * tests prove gt_sup_take_ready reports that moment exactly once per
 * start, with the right pid and the ms from fork to first beat. Also: a
 * restarted child is reported again; a stale beat from a killed pid never
 * counts; a report that doesn't fit waits for the next call with its
 * value still exact; nothing is reported during shutdown.
 * Runs against tests/fake_proc.h; time is passed in, so nothing sleeps.
 * Run under make test / asan / memcheck. Implements SRY-01 through SRY-06.
 *
 * What these tests cannot prove: that a real child's first beat reaches
 * sup.sock (the WSL and Pi runs of tools/child_faults.sh). */
#include <stddef.h>
#include <stdint.h>

#include "check.h"
#include "fake_proc.h"
#include "heartbeat.h"
#include "supervisor.h"

static char *const STORAGE_ARGV[] = { "storage_main", "/var/lib/plantpi", "/run/plantpi/storage.sock", NULL };
static char *const HUB_ARGV[]     = { "hub_main", "/run/plantpi/hub.sock", "/run/plantpi/storage.sock", NULL };

#define START_MS 50000u

/* The pid the fake hands out for the first spawn, then the next. */
#define FIRST_PID  (FAKE_PROC_FIRST_PID + 0u)
#define SECOND_PID (FAKE_PROC_FIRST_PID + 1u)

/* An exit code a crashing child might return. */
#define CRASH_EXIT_CODE 1

/* Send one beat for child_id from `pid` (not necessarily the current one).
 * Returns gt_sup_beat's answer (1 accepted, 0 dropped). */
static int beat_from(gt_supervisor *supervisor, uint8_t child_id, uint32_t pid, uint64_t now_ms)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = child_id, .pid = pid,
                   .progress = 1, .stall_ms = 0 };
    return gt_sup_beat(supervisor, &beat, now_ms);
}

/* Only the hub registered and started at START_MS (pid FIRST_PID), not
 * yet beaten. */
static void setup_hub_started(gt_supervisor *supervisor, fake_proc *fake)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_init(supervisor, fake_proc_ops(fake), fake);
    gt_sup_add_child(supervisor, GT_CHILD_HUB, HUB_ARGV);
    CHECK_EQ(gt_sup_step(supervisor, START_MS, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(supervisor->children[GT_CHILD_HUB].watch.pid, FIRST_PID);
}

/* ---- SRY-01: the first beat reports READY once ----
 * Before any beat there is nothing to report. The hub beats 250 ms after
 * its fork: one READY for the hub, its pid, value 250. */
static void test_sry01_first_beat_reports_ready(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    setup_hub_started(&supervisor, &fake);

    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    CHECK_EQ(beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 250u), 1);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_READY);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, FIRST_PID);
    CHECK_EQ(events[0].value, 250u);
}

/* ---- SRY-02: later beats report nothing ----
 * Once READY is reported, a second call with no new beat and a call after
 * another beat a second later both report nothing. */
static void test_sry02_later_beats_report_nothing(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    setup_hub_started(&supervisor, &fake);

    beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 250u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    CHECK_EQ(beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 1250u), 1);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);
}

/* The running hub (already reported READY) crashes at crash_ms and is
 * restarted after the 1 s backoff as SECOND_PID. Returns the restart time. */
static uint64_t crash_and_restart_hub(gt_supervisor *supervisor, fake_proc *fake, uint64_t crash_ms)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    fake_proc_push_exit(fake, FIRST_PID, CRASH_EXIT_CODE, 0);
    CHECK_EQ(gt_sup_step(supervisor, crash_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);

    uint64_t restart_ms = crash_ms + GT_SUP_BACKOFF_MIN_MS;
    CHECK_EQ(gt_sup_step(supervisor, restart_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(supervisor->children[GT_CHILD_HUB].watch.pid, SECOND_PID);
    return restart_ms;
}

/* ---- SRY-03: a restarted child is reported again ----
 * The hub reports READY, crashes 2 s after its fork and is restarted 1 s
 * later. Nothing is reported while it is down or before the new pid
 * beats; its first beat, 400 ms after the restart, reports READY for the
 * new pid with value 400 (from the new fork, not the first one). */
static void test_sry03_restart_reported_again(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    setup_hub_started(&supervisor, &fake);
    beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 250u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    uint64_t restart_ms = crash_and_restart_hub(&supervisor, &fake, START_MS + 2000u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    CHECK_EQ(beat_from(&supervisor, GT_CHILD_HUB, SECOND_PID, restart_ms + 400u), 1);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_READY);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, SECOND_PID);
    CHECK_EQ(events[0].value, 400u);
}

/* ---- SRY-04: a stale beat from the old pid isn't READY ----
 * After the restart, a beat still carrying the killed pid (left in
 * sup.sock) is dropped, and the new child is not reported ready. */
static void test_sry04_stale_beat_not_ready(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    setup_hub_started(&supervisor, &fake);
    beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 250u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    uint64_t restart_ms = crash_and_restart_hub(&supervisor, &fake, START_MS + 2000u);
    CHECK_EQ(beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, restart_ms + 100u), 0);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);
}

/* ---- SRY-05: no room waits; the value stays exact ----
 * Storage beats 100 ms after its fork, which lets the hub start then; the
 * hub beats 300 ms after START_MS (200 ms after its own fork). With room
 * for one event, the first call reports storage (child_id order, value
 * 100). Both beat again a second later; the next call reports the hub
 * with value 200, from its first beat, not the later one. Then nothing. */
static void test_sry05_full_list_waits_value_exact(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    beat_from(&supervisor, GT_CHILD_STORAGE, FIRST_PID, START_MS + 100u);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 100u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].watch.pid, SECOND_PID);
    beat_from(&supervisor, GT_CHILD_HUB, SECOND_PID, START_MS + 300u);

    CHECK_EQ(gt_sup_take_ready(&supervisor, events, 1), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_READY);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    CHECK_EQ(events[0].value, 100u);

    beat_from(&supervisor, GT_CHILD_STORAGE, FIRST_PID, START_MS + 1300u);
    beat_from(&supervisor, GT_CHILD_HUB, SECOND_PID, START_MS + 1300u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, 1), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_READY);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, SECOND_PID);
    CHECK_EQ(events[0].value, 200u);

    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);
}

/* ---- SRY-06: nothing during shutdown, or for bad args ----
 * The hub beats, then shutdown begins before the report is taken: nothing
 * is reported. NULL supervisor or events, or capacity 0, report nothing. */
static void test_sry06_nothing_in_shutdown_or_bad_args(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    setup_hub_started(&supervisor, &fake);
    beat_from(&supervisor, GT_CHILD_HUB, FIRST_PID, START_MS + 250u);

    CHECK_EQ(gt_sup_take_ready(NULL, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, NULL, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, 0), 0u);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX), 0u);
}

static const test_case_t tests[] = {
    {"SRY-01", "the first beat reports READY once", test_sry01_first_beat_reports_ready},
    {"SRY-02", "later beats report nothing", test_sry02_later_beats_report_nothing},
    {"SRY-03", "a restarted child is reported again", test_sry03_restart_reported_again},
    {"SRY-04", "a stale beat from the old pid isn't READY", test_sry04_stale_beat_not_ready},
    {"SRY-05", "no room waits; the value stays exact", test_sry05_full_list_waits_value_exact},
    {"SRY-06", "nothing during shutdown, or for bad args",
     test_sry06_nothing_in_shutdown_or_bad_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
