/* Unit tests for the supervisor's shutdown (src/supervisor/supervisor.c):
 * gt_sup_begin_shutdown, gt_sup_shutdown_done, and gt_sup_step while
 * shutting down.
 *
 * Purpose: prove the supervisor stops the system the way Sensor-Pipeline.md
 * "Decisions (Mechanism E)" says: one child at a time in reverse start
 * order (soil, light, hub, storage), SIGTERM first and SIGKILL only after
 * 5 s, the next child only once the last is reaped (so the hub can drain
 * into a still-running storage, and storage flushes last), and nothing
 * restarted or counted as a failure on the way down. Runs against
 * tests/fake_proc.h; time is passed in, so nothing sleeps. Run under make
 * test / asan / memcheck. Implements SDN-01 through SDN-09.
 *
 * What these tests cannot prove: that real children flush and exit on
 * SIGTERM (steps E7 and E10), or that systemd's 30 s stop timeout backs
 * this up (step E9). */
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include "check.h"
#include "fake_proc.h"
#include "heartbeat.h"
#include "supervisor.h"

static char *const STORAGE_ARGV[] = { "storage_main", "/var/lib/plantpi", "/run/plantpi/storage.sock", NULL };
static char *const HUB_ARGV[]     = { "hub_main", "/run/plantpi/hub.sock", "/run/plantpi/storage.sock", NULL };
static char *const LIGHT_ARGV[]   = { "light_sensor", "/run/plantpi/hub.sock", NULL };
static char *const SOIL_ARGV[]    = { "soil_sensor", "/run/plantpi/hub.sock", NULL };

#define START_MS 50000u

/* Pids the fake hands out at bring-up, in start order (fake_proc.h). */
#define STORAGE_PID (FAKE_PROC_FIRST_PID + 0u)
#define HUB_PID     (FAKE_PROC_FIRST_PID + 1u)
#define LIGHT_PID   (FAKE_PROC_FIRST_PID + 2u)
#define SOIL_PID    (FAKE_PROC_FIRST_PID + 3u)
#define NOTIFY_PID  (FAKE_PROC_FIRST_PID + 4u)   /* SDN-08 and SDN-09 */
#define WEB_PID     (FAKE_PROC_FIRST_PID + 5u)   /* SDN-09 only */

/* SDN-01..07 run the sensor pipeline alone (the service without -N):
 * storage, hub, light and soil. The notifier's place in the order is
 * SDN-08's (-N, five children); the web dashboard's is SDN-09's (-N and
 * -W, all six). */
#define PIPELINE_CHILDREN 4
#define NOTIFY_RUN_CHILDREN (PIPELINE_CHILDREN + 1)

static char *const NOTIFY_ARGV[] = { "plant_notify", "/var/lib/plantpi", "/var/lib/plantpi-notify", NULL };
static char *const WEB_ARGV[] = { "web_server", "-p", "8080", "/var/lib/plantpi", "build/web", NULL };

/* Beat from every running child, as healthy children do once a second. */
static void beat_all(gt_supervisor *supervisor, uint64_t now_ms)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        uint32_t running_pid = supervisor->children[child_id].watch.pid;
        if (running_pid != 0) {
            gt_hb beat = { .type = GT_HB_BEAT, .child_id = child_id, .pid = running_pid,
                           .progress = 1, .stall_ms = 0 };
            gt_sup_beat(supervisor, &beat, now_ms);
        }
    }
}

/* The first event in events[0..event_count-1] of `kind` for `child_id`,
 * or NULL if there is none. */
static const gt_sup_event *find_event(const gt_sup_event events[], size_t event_count,
                                      gt_sup_event_kind kind, uint8_t child_id)
{
    for (size_t event_index = 0; event_index < event_count; event_index++) {
        if (events[event_index].kind == kind && events[event_index].child_id == child_id) {
            return &events[event_index];
        }
    }
    return NULL;
}

/* All four children registered and running (pids 1000-1003), each having
 * beaten, 2 s after bring-up. Returns the time reached. */
static uint64_t setup_all_running(gt_supervisor *supervisor, fake_proc *fake)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = START_MS;
    gt_sup_init(supervisor, fake_proc_ops(fake), fake);
    gt_sup_add_child(supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_LIGHT, LIGHT_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_SOIL, SOIL_ARGV);

    /* Invariant: `started` children are running and have beaten. */
    for (int started = 0; started < PIPELINE_CHILDREN; started++) {
        CHECK_EQ(gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        now_ms += 100u;
        beat_all(supervisor, now_ms);
    }
    now_ms += 2000u;
    beat_all(supervisor, now_ms);
    CHECK_EQ(gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(fake->spawn_count, PIPELINE_CHILDREN);
    return now_ms;
}

/* ---- SDN-01: shutdown sends SIGTERM to soil first, only ----
 * The first step after gt_sup_begin_shutdown sends SIGTERM to soil (last
 * started, first stopped) and reports STOP with its pid. No other child
 * gets a signal yet, and nothing is reported as done. */
static void test_sdn01_soil_stopped_first(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STOP);
    CHECK_EQ(events[0].child_id, GT_CHILD_SOIL);
    CHECK_EQ(events[0].pid, SOIL_PID);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_pid[0], SOIL_PID);
    CHECK_EQ(fake.killed_signal[0], SIGTERM);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 0);
}

/* ---- SDN-02: soil, light, hub, storage, one at a time ----
 * Each child exits cleanly 100 ms after its SIGTERM. A step while it is
 * still running sends nothing new; the step that reaps it reports its
 * EXIT (value 0: no restart) and STOPs the next child in the same pass.
 * The four SIGTERMs go out in reverse start order, and shutdown is done
 * only once storage, the last, has been reaped. */
static void test_sdn02_reverse_order_one_at_a_time(void)
{
    const uint8_t stop_order[] = { GT_CHILD_SOIL, GT_CHILD_LIGHT, GT_CHILD_HUB, GT_CHILD_STORAGE };
    const uint32_t stop_order_pid[] = { SOIL_PID, LIGHT_PID, HUB_PID, STORAGE_PID };
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    /* Invariant: the children before stop_index are reaped, and
     * stop_order[stop_index] has been sent SIGTERM and is still running. */
    for (size_t stop_index = 0; stop_index < 4; stop_index++) {
        now_ms += 50u;
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 0u);
        CHECK_EQ(fake.kill_calls, (int)stop_index + 1);

        fake_proc_push_exit(&fake, stop_order_pid[stop_index], 0, 0);
        now_ms += 50u;
        size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);
        const gt_sup_event *exit_event =
            find_event(events, event_count, GT_SUP_EV_EXIT, stop_order[stop_index]);
        CHECK(exit_event != NULL);
        if (exit_event != NULL) {
            CHECK_EQ(exit_event->value, 0u);
        }
        if (stop_index + 1 < 4) {
            CHECK(find_event(events, event_count, GT_SUP_EV_STOP, stop_order[stop_index + 1]) != NULL);
            CHECK_EQ(gt_sup_shutdown_done(&supervisor), 0);
        }
    }

    CHECK_EQ(fake.kill_calls, 4);
    for (size_t stop_index = 0; stop_index < 4; stop_index++) {
        CHECK_EQ(fake.killed_pid[stop_index], stop_order_pid[stop_index]);
        CHECK_EQ(fake.killed_signal[stop_index], SIGTERM);
    }
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 1);
}

/* ---- SDN-03: a child ignoring SIGTERM is killed after 5 s ----
 * Soil gets SIGTERM and keeps running. At +4999 nothing happens; at
 * +5000 it gets SIGKILL and KILL_FORCED reports 5000 ms. Light is not
 * stopped until soil has been reaped; then light gets its SIGTERM. */
static void test_sdn03_sigkill_after_grace(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t stop_ms = setup_all_running(&supervisor, &fake);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, stop_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    CHECK_EQ(gt_sup_step(&supervisor, stop_ms + 4999u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(fake.kill_calls, 1);

    CHECK_EQ(gt_sup_step(&supervisor, stop_ms + GT_SUP_STOP_GRACE_MS, events,
                         GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_KILL_FORCED);
    CHECK_EQ(events[0].child_id, GT_CHILD_SOIL);
    CHECK_EQ(events[0].pid, SOIL_PID);
    CHECK_EQ(events[0].value, GT_SUP_STOP_GRACE_MS);
    CHECK_EQ(fake.kill_calls, 2);
    CHECK_EQ(fake.killed_pid[1], SOIL_PID);
    CHECK_EQ(fake.killed_signal[1], SIGKILL);

    CHECK_EQ(gt_sup_step(&supervisor, stop_ms + 6000u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(fake.kill_calls, 2);

    fake_proc_push_exit(&fake, SOIL_PID, 0, SIGKILL);
    size_t event_count = gt_sup_step(&supervisor, stop_ms + 6100u, events, GT_SUP_STEP_EVENTS_MAX);
    const gt_sup_event *exit_event = find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_SOIL);
    CHECK(exit_event != NULL);
    if (exit_event != NULL) {
        CHECK_EQ(exit_event->killed_by_supervisor, 1);
    }
    CHECK(find_event(events, event_count, GT_SUP_EV_STOP, GT_CHILD_LIGHT) != NULL);
    CHECK_EQ(fake.killed_pid[2], LIGHT_PID);
    CHECK_EQ(fake.killed_signal[2], SIGTERM);
}

/* ---- SDN-04: nothing restarts during shutdown ----
 * Light crashed just before shutdown and is waiting out its 1 s backoff.
 * Then shutdown begins, and the hub crashes while soil is being stopped.
 * The hub's EXIT is still reported, but with value 0 and no failure
 * counted; and neither the hub nor light is ever started again, even
 * well past their backoff. */
static void test_sdn04_nothing_restarts(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, LIGHT_PID, 1, 0);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);
    CHECK_EQ(supervisor.children[GT_CHILD_LIGHT].failures, 1u);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms + 100u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STOP);

    fake_proc_push_exit(&fake, HUB_PID, 1, 0);
    size_t event_count = gt_sup_step(&supervisor, now_ms + 200u, events, GT_SUP_STEP_EVENTS_MAX);
    const gt_sup_event *hub_exit = find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_HUB);
    CHECK(hub_exit != NULL);
    if (hub_exit != NULL) {
        CHECK_EQ(hub_exit->value, 0u);
    }
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].failures, 0u);

    gt_sup_step(&supervisor, now_ms + 3000u, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK_EQ(fake.spawn_count, PIPELINE_CHILDREN);
    CHECK_EQ(supervisor.children[GT_CHILD_LIGHT].watch.pid, 0u);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].watch.pid, 0u);
}

/* ---- SDN-05: no heartbeat kills during shutdown ----
 * Once shutdown begins, every child goes quiet (a child busy flushing on
 * its way out may stop beating). 5 s after their last beats, normally a
 * TIMEOUT for each, only the shutdown's own SIGKILL of soil (whose grace
 * is up) happens: storage, hub and light wait for their turn and get
 * SIGTERM, not a heartbeat SIGKILL. */
static void test_sdn05_no_heartbeat_kills(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t last_beat_ms = setup_all_running(&supervisor, &fake);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, last_beat_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    CHECK_EQ(gt_sup_step(&supervisor, last_beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS, events,
                         GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_KILL_FORCED);
    CHECK_EQ(events[0].child_id, GT_CHILD_SOIL);
    CHECK_EQ(fake.kill_calls, 2);
}

/* ---- SDN-06: an unkillable child holds the shutdown ----
 * Soil ignores SIGTERM and then never dies of its SIGKILL (stuck in the
 * kernel). 5 s after the SIGKILL it is reported UNKILLABLE (value 5000).
 * Light is never sent SIGTERM meanwhile, and shutdown is not done:
 * systemd's stop timeout is what ends this (step E9). */
static void test_sdn06_unkillable_holds_shutdown(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t stop_ms = setup_all_running(&supervisor, &fake);
    uint64_t kill_ms = stop_ms + GT_SUP_STOP_GRACE_MS;

    gt_sup_begin_shutdown(&supervisor);
    gt_sup_step(&supervisor, stop_ms, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_KILL_FORCED);

    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 4999u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + GT_SUP_UNKILLABLE_REPORT_MS, events,
                         GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_UNKILLABLE);
    CHECK_EQ(events[0].child_id, GT_CHILD_SOIL);
    CHECK_EQ(events[0].value, GT_SUP_UNKILLABLE_REPORT_MS);

    CHECK_EQ(fake.kill_calls, 2);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 0);
}

/* ---- SDN-07: done only after shutdown, NULL-safe ----
 * An empty supervisor isn't "done" before shutdown begins, and is right
 * after. With storage running and the hub / light registered but never
 * started (bring-up was cut short), shutdown goes straight to storage
 * and is done once it is reaped. Calling begin a second time sends no
 * second SIGTERM. NULL begin does nothing; NULL done is 0. */
static void test_sdn07_done_rules_and_null(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];

    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 0);
    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 1);

    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_LIGHT, LIGHT_ARGV);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, GT_SUP_STEP_EVENTS_MAX), 1u);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 100u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STOP);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 200u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 0);

    fake_proc_push_exit(&fake, STORAGE_PID, 0, 0);
    gt_sup_step(&supervisor, START_MS + 300u, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK_EQ(gt_sup_shutdown_done(&supervisor), 1);
    CHECK_EQ(fake.spawn_count, 1);

    gt_sup_begin_shutdown(NULL);
    CHECK_EQ(gt_sup_shutdown_done(NULL), 0);
}

/* ---- SDN-08: the notifier is stopped first, before soil ----
 * All five running (the service with -N). Shutdown SIGTERMs plant_notify
 * alone first (it started last, and only reads what the others store);
 * soil gets its SIGTERM only once the notifier is reaped. */
static void test_sdn08_notify_stopped_first(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = START_MS;
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_LIGHT, LIGHT_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_SOIL, SOIL_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_NOTIFY, NOTIFY_ARGV);
    /* Invariant: `started` children are running and have beaten. */
    for (int started = 0; started < NOTIFY_RUN_CHILDREN; started++) {
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        now_ms += 100u;
        beat_all(&supervisor, now_ms);
    }
    CHECK_EQ(fake.spawn_count, NOTIFY_RUN_CHILDREN);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STOP);
    CHECK_EQ(events[0].child_id, GT_CHILD_NOTIFY);
    CHECK_EQ(events[0].pid, NOTIFY_PID);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_signal[0], SIGTERM);

    fake_proc_push_exit(&fake, NOTIFY_PID, 0, 0);
    size_t event_count = gt_sup_step(&supervisor, now_ms + 100u, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_NOTIFY) != NULL);
    CHECK(find_event(events, event_count, GT_SUP_EV_STOP, GT_CHILD_SOIL) != NULL);
    CHECK_EQ(fake.killed_pid[1], SOIL_PID);
}

/* ---- SDN-09: the web dashboard is stopped first, then the notifier ----
 * All six running (the service with -N and -W). The dashboard started
 * last, so shutdown SIGTERMs it alone first; the notifier gets its SIGTERM
 * only once the dashboard is reaped, and soil only after the notifier. */
static void test_sdn09_web_stopped_first(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = START_MS;
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_LIGHT, LIGHT_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_SOIL, SOIL_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_NOTIFY, NOTIFY_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_WEB, WEB_ARGV);
    /* Invariant: `started` children are running and have beaten. */
    for (int started = 0; started < GT_CHILD_COUNT; started++) {
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        now_ms += 100u;
        beat_all(&supervisor, now_ms);
    }
    CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT);

    gt_sup_begin_shutdown(&supervisor);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STOP);
    CHECK_EQ(events[0].child_id, GT_CHILD_WEB);
    CHECK_EQ(events[0].pid, WEB_PID);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_signal[0], SIGTERM);

    fake_proc_push_exit(&fake, WEB_PID, 0, 0);
    size_t event_count = gt_sup_step(&supervisor, now_ms + 100u, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_WEB) != NULL);
    CHECK(find_event(events, event_count, GT_SUP_EV_STOP, GT_CHILD_NOTIFY) != NULL);
    CHECK_EQ(fake.killed_pid[1], NOTIFY_PID);

    fake_proc_push_exit(&fake, NOTIFY_PID, 0, 0);
    event_count = gt_sup_step(&supervisor, now_ms + 200u, events, GT_SUP_STEP_EVENTS_MAX);
    CHECK(find_event(events, event_count, GT_SUP_EV_STOP, GT_CHILD_SOIL) != NULL);
    CHECK_EQ(fake.killed_pid[2], SOIL_PID);
}

static const test_case_t tests[] = {
    {"SDN-01", "shutdown sends SIGTERM to soil first, only", test_sdn01_soil_stopped_first},
    {"SDN-02", "soil, light, hub, storage, one at a time",
     test_sdn02_reverse_order_one_at_a_time},
    {"SDN-03", "a child ignoring SIGTERM is killed after 5 s", test_sdn03_sigkill_after_grace},
    {"SDN-04", "nothing restarts during shutdown", test_sdn04_nothing_restarts},
    {"SDN-05", "no heartbeat kills during shutdown", test_sdn05_no_heartbeat_kills},
    {"SDN-06", "an unkillable child holds the shutdown", test_sdn06_unkillable_holds_shutdown},
    {"SDN-07", "done only after shutdown, NULL-safe", test_sdn07_done_rules_and_null},
    {"SDN-08", "the notifier is stopped first, before soil", test_sdn08_notify_stopped_first},
    {"SDN-09", "the dashboard stops first, then notifier", test_sdn09_web_stopped_first},
};

int main(void)
{
    return RUN_TESTS(tests);
}
