/* Unit tests for the supervisor's exits, kills and restarts
 * (src/supervisor/supervisor.c): gt_sup_step's reap and health phases, and its
 * restarts after the backoff.
 *
 * Purpose: prove the supervisor keeps Mechanism E's promises when a child
 * fails (DESIGN.md Failure-mode table, Supervisor rows): a crash is
 * reported and only that child restarts, after the backoff; a hung or
 * stalled child is SIGKILLed once and replaced only after it is reaped;
 * an unkillable child is reported every 5 s and never replaced; failed
 * starts and the 10th failure in a row are reported; 60 s of health
 * resets the count; and exits that don't fit in this pass's events wait
 * for the next pass instead of being lost. Every one of the six children
 * is watched and replaced the same way, a restarted child is judged only
 * by its own beats, and a child that crashes at once on every start is
 * held to a handful of restarts in 10 minutes by gt_sup_step itself.
 * Runs against tests/fake_proc.h with scripted exits; time is passed in,
 * so nothing sleeps. Run under make test / asan / memcheck. Implements
 * SRS-01 through SRS-15.
 *
 * What these tests cannot prove: that a real SIGKILL ends a real process
 * or that waitpid reports it this way (step E5), or the shutdown order
 * (step E4c). */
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
static char *const NOTIFY_ARGV[]  = { "plant_notify", "/var/lib/plantpi", "/var/lib/plantpi-notify", NULL };
static char *const WEB_ARGV[]     = { "web_server", "-p", "8080", "/var/lib/plantpi", "build/web", NULL };

#define START_MS 50000u

/* Pids the fake hands out at bring-up, in start order (fake_proc.h). */
#define STORAGE_PID (FAKE_PROC_FIRST_PID + 0u)
#define HUB_PID     (FAKE_PROC_FIRST_PID + 1u)
#define LIGHT_PID   (FAKE_PROC_FIRST_PID + 2u)
#define SOIL_PID    (FAKE_PROC_FIRST_PID + 3u)
#define NOTIFY_PID  (FAKE_PROC_FIRST_PID + 4u)
#define WEB_PID     (FAKE_PROC_FIRST_PID + 5u)
/* The pid the next spawn after bring-up gets (the first restart). */
#define FIRST_RESTART_PID (FAKE_PROC_FIRST_PID + 6u)

/* An exit code a crashing child might return. */
#define CRASH_EXIT_CODE 1

/* Send a beat from the child's current pid with the given stall_ms.
 * Returns gt_sup_beat's answer (1 accepted, 0 dropped). */
static int beat_with_stall(gt_supervisor *supervisor, uint8_t child_id, uint32_t stall_ms,
                           uint64_t now_ms)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = child_id,
                   .pid = supervisor->children[child_id].watch.pid,
                   .progress = 1, .stall_ms = stall_ms };
    return gt_sup_beat(supervisor, &beat, now_ms);
}

/* Beat from every running child except `skipped_child_id` (0 = skip
 * none), as healthy children do once a second. */
static void beat_all_except(gt_supervisor *supervisor, uint8_t skipped_child_id, uint64_t now_ms)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        if (child_id != skipped_child_id && supervisor->children[child_id].watch.pid != 0) {
            beat_with_stall(supervisor, child_id, 0, now_ms);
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

/* All six children registered and brought up (pids 1000-1005), each
 * beating 100 ms after its start, then run healthily (every child beats
 * once a second, every step reports nothing) for 2 s, so no later exit
 * counts as "within 1 s of fork". Returns the time reached. */
static uint64_t setup_all_running(gt_supervisor *supervisor, fake_proc *fake)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = START_MS;
    gt_sup_init(supervisor, fake_proc_ops(fake), fake);
    gt_sup_add_child(supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_LIGHT, LIGHT_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_SOIL, SOIL_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_NOTIFY, NOTIFY_ARGV);
    gt_sup_add_child(supervisor, GT_CHILD_WEB, WEB_ARGV);

    /* Invariant: `started` children are running and have beaten. */
    for (int started = 0; started < GT_CHILD_COUNT; started++) {
        CHECK_EQ(gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        now_ms += 100u;
        beat_all_except(supervisor, 0, now_ms);
    }

    uint64_t healthy_until_ms = now_ms + 2000u;
    /* Invariant: every child beat at now_ms, so none is near its 5 s. */
    while (now_ms < healthy_until_ms) {
        now_ms += 1000u;
        beat_all_except(supervisor, 0, now_ms);
        CHECK_EQ(gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    }
    CHECK_EQ(fake->spawn_count, GT_CHILD_COUNT);
    return now_ms;
}

/* ---- SRS-01: a crashed hub restarts alone, after 1 s ----
 * The hub exits with code 1. That step reports one EXIT (its pid, code 1,
 * no signal, not killed by the supervisor, 1000 ms until the restart)
 * and marks it stopped. No restart at +999; at +1000 the hub, and only
 * the hub, is spawned again with a new pid. Nothing is killed. */
static void test_srs01_crash_restarts_alone(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, HUB_PID, CRASH_EXIT_CODE, 0);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, HUB_PID);
    CHECK_EQ(events[0].exit_code, CRASH_EXIT_CODE);
    CHECK_EQ(events[0].signal_number, 0);
    CHECK_EQ(events[0].killed_by_supervisor, 0);
    CHECK_EQ(events[0].value, GT_SUP_BACKOFF_MIN_MS);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].watch.pid, 0u);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].failures, 1u);

    beat_all_except(&supervisor, 0, now_ms + 999u);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms + 999u, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    beat_all_except(&supervisor, 0, now_ms + GT_SUP_BACKOFF_MIN_MS);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms + GT_SUP_BACKOFF_MIN_MS, events,
                         GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, FIRST_RESTART_PID);
    CHECK(fake.spawned_argv[GT_CHILD_COUNT] == HUB_ARGV);
    CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT + 1);
    CHECK_EQ(fake.kill_calls, 0);
}

/* Only the hub registered, started at START_MS (pid 1000) and beaten
 * 100 ms later. With nothing else running, a test can jump ahead by a
 * whole backoff without keeping other children alive. Returns the time
 * of that first beat. */
static uint64_t setup_hub_only(gt_supervisor *supervisor, fake_proc *fake)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_init(supervisor, fake_proc_ops(fake), fake);
    gt_sup_add_child(supervisor, GT_CHILD_HUB, HUB_ARGV);
    CHECK_EQ(gt_sup_step(supervisor, START_MS, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(beat_with_stall(supervisor, GT_CHILD_HUB, 0, START_MS + 100u), 1);
    return START_MS + 100u;
}

/* The running hub exits with exit_code; one step at now_ms reaps it.
 * Copies that step's EXIT event into *exit_event_out (CHECK fails if
 * there is none) and returns how many events the step reported. */
static size_t crash_hub(gt_supervisor *supervisor, fake_proc *fake, int exit_code,
                        uint64_t now_ms, gt_sup_event events[], gt_sup_event *exit_event_out)
{
    fake_proc_push_exit(fake, supervisor->children[GT_CHILD_HUB].watch.pid, exit_code, 0);
    size_t event_count = gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);
    const gt_sup_event *exit_event = find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_HUB);
    CHECK(exit_event != NULL);
    if (exit_event != NULL) {
        *exit_event_out = *exit_event;
    }
    return event_count;
}

/* ---- SRS-02: crashes in a row wait 1, 2, then 4 s ----
 * The hub crashes, is restarted after the wait its EXIT reported, and
 * crashes again 100 ms later, three times. The three EXIT events report
 * 1000, 2000 and 4000 ms (gt_sup_backoff_ms for 1, 2 and 3 failures). */
static void test_srs02_backoff_grows(void)
{
    const uint32_t expected_wait_ms[] = { 1000u, 2000u, 4000u };
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_event exit_event = {0};
    uint64_t now_ms = setup_hub_only(&supervisor, &fake);

    /* Invariant: the hub is running and has failed crash_index times. */
    for (size_t crash_index = 0; crash_index < 3; crash_index++) {
        crash_hub(&supervisor, &fake, CRASH_EXIT_CODE, now_ms, events, &exit_event);
        CHECK_EQ(exit_event.value, expected_wait_ms[crash_index]);
        now_ms += exit_event.value;
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        CHECK_EQ(events[0].kind, GT_SUP_EV_START);
        now_ms += 100u;
    }
}

/* Step once a second after from_ms, up to but not including until_ms.
 * Every running child except `skipped_child_id` beats before each step,
 * and every step must report nothing. */
static void run_quietly(gt_supervisor *supervisor, uint8_t skipped_child_id,
                        uint64_t from_ms, uint64_t until_ms)
{
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    /* Invariant: every step before now_ms reported no events. */
    for (uint64_t now_ms = from_ms + 1000u; now_ms < until_ms; now_ms += 1000u) {
        beat_all_except(supervisor, skipped_child_id, now_ms);
        CHECK_EQ(gt_sup_step(supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    }
}

/* ---- SRS-03: a silent child is killed once, then replaced ----
 * Light stops beating; the others keep beating. 5 s after its last beat
 * one step reports TIMEOUT (its pid, last progress 1) and sends it one
 * SIGKILL. Until it is reaped it is neither killed again nor replaced.
 * Once reaped (signal 9): EXIT with killed_by_supervisor 1 and a 1000 ms
 * wait, then a new light starts. */
static void test_srs03_timeout_kill_then_restart(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t last_light_beat_ms = setup_all_running(&supervisor, &fake);
    uint64_t kill_ms = last_light_beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS;

    run_quietly(&supervisor, GT_CHILD_LIGHT, last_light_beat_ms, kill_ms);
    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_TIMEOUT);
    CHECK_EQ(events[0].child_id, GT_CHILD_LIGHT);
    CHECK_EQ(events[0].pid, LIGHT_PID);
    CHECK_EQ(events[0].value, 1u);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_pid[0], LIGHT_PID);
    CHECK_EQ(fake.killed_signal[0], SIGKILL);

    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 1000u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 1000u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT);

    fake_proc_push_exit(&fake, LIGHT_PID, 0, SIGKILL);
    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 2000u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 2000u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);
    CHECK_EQ(events[0].child_id, GT_CHILD_LIGHT);
    CHECK_EQ(events[0].signal_number, SIGKILL);
    CHECK_EQ(events[0].killed_by_supervisor, 1);
    CHECK_EQ(events[0].value, GT_SUP_BACKOFF_MIN_MS);

    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 3000u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 3000u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_LIGHT);
    CHECK_EQ(events[0].pid, FIRST_RESTART_PID);
}

/* ---- SRS-04: stalled storage is killed as STALLED ----
 * Storage keeps beating, but its beat says the flush thread hasn't
 * finished a pass for 30001 ms. The next step reports STALLED (value
 * 30001) and SIGKILLs storage's pid, and only storage's. */
static void test_srs04_stalled_storage_killed(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake) + 1000u;

    beat_all_except(&supervisor, GT_CHILD_STORAGE, now_ms);
    CHECK_EQ(beat_with_stall(&supervisor, GT_CHILD_STORAGE, GT_SUP_STALL_MAX_MS + 1u, now_ms), 1);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_STALLED);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    CHECK_EQ(events[0].pid, STORAGE_PID);
    CHECK_EQ(events[0].value, GT_SUP_STALL_MAX_MS + 1u);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_pid[0], STORAGE_PID);
    CHECK_EQ(fake.killed_signal[0], SIGKILL);
}

/* ---- SRS-05: unkillable child reported, never replaced ----
 * Light is SIGKILLed for a timeout but never exits (stuck in the kernel,
 * e.g. on a stalled SD card). No UNKILLABLE at +4999 after the kill; one
 * at +5000 (value 5000) and again at +10000 (value 10000). Throughout,
 * no replacement is spawned and no second SIGKILL is sent, so two copies
 * can never run at once. */
static void test_srs05_unkillable_reported(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t last_light_beat_ms = setup_all_running(&supervisor, &fake);
    uint64_t kill_ms = last_light_beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS;

    run_quietly(&supervisor, GT_CHILD_LIGHT, last_light_beat_ms, kill_ms);
    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(fake.kill_calls, 1);

    run_quietly(&supervisor, GT_CHILD_LIGHT, kill_ms, kill_ms + 4999u);
    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 4999u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 4999u, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 5000u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 5000u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_UNKILLABLE);
    CHECK_EQ(events[0].child_id, GT_CHILD_LIGHT);
    CHECK_EQ(events[0].pid, LIGHT_PID);
    CHECK_EQ(events[0].value, 5000u);

    run_quietly(&supervisor, GT_CHILD_LIGHT, kill_ms + 5000u, kill_ms + 10000u);
    beat_all_except(&supervisor, GT_CHILD_LIGHT, kill_ms + 10000u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms + 10000u, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_UNKILLABLE);
    CHECK_EQ(events[0].value, 10000u);

    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT);
}

/* ---- SRS-06: an outside SIGKILL isn't the supervisor's ----
 * The hub dies of signal 9 that the supervisor never sent (the kernel's
 * OOM killer, or a person running kill -9). EXIT reports signal 9 with
 * killed_by_supervisor 0, so supervisor_main logs cause=external, and
 * the hub is restarted like any crash. */
static void test_srs06_external_sigkill(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, HUB_PID, 0, SIGKILL);
    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].signal_number, SIGKILL);
    CHECK_EQ(events[0].killed_by_supervisor, 0);
    CHECK_EQ(events[0].value, GT_SUP_BACKOFF_MIN_MS);
    CHECK_EQ(fake.kill_calls, 0);
}

/* ---- SRS-07: exit 127 or a quick exit is a failed start ----
 * Three hub runs. The first runs 2 s, then exits with 127 (exec failed:
 * e.g. a wrong path in argv): START_FAILED. The second exits with code 0
 * only 500 ms after its fork: START_FAILED. The third runs 2 s, beating,
 * then crashes with code 1: a plain crash, no START_FAILED. */
static void test_srs07_failed_start_reported(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_event exit_event = {0};
    size_t event_count;
    setup_hub_only(&supervisor, &fake);

    uint64_t exec_failed_ms = START_MS + 2000u;
    event_count = crash_hub(&supervisor, &fake, GT_SUP_EXEC_FAILED_CODE, exec_failed_ms,
                            events, &exit_event);
    CHECK(find_event(events, event_count, GT_SUP_EV_START_FAILED, GT_CHILD_HUB) != NULL);

    uint64_t second_fork_ms = exec_failed_ms + exit_event.value;
    CHECK_EQ(gt_sup_step(&supervisor, second_fork_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    event_count = crash_hub(&supervisor, &fake, 0, second_fork_ms + 500u, events, &exit_event);
    CHECK(find_event(events, event_count, GT_SUP_EV_START_FAILED, GT_CHILD_HUB) != NULL);

    uint64_t third_fork_ms = second_fork_ms + 500u + exit_event.value;
    CHECK_EQ(gt_sup_step(&supervisor, third_fork_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(beat_with_stall(&supervisor, GT_CHILD_HUB, 0, third_fork_ms + 1000u), 1);
    event_count = crash_hub(&supervisor, &fake, CRASH_EXIT_CODE, third_fork_ms + 2000u,
                            events, &exit_event);
    CHECK(find_event(events, event_count, GT_SUP_EV_START_FAILED, GT_CHILD_HUB) == NULL);
}

/* ---- SRS-08: the 10th failure in a row is DEGRADED, once ----
 * The hub crashes 10 ms after every start, 11 times. Each EXIT reports
 * the backoff for that many failures. Only the crash that makes 10 in a
 * row also reports DEGRADED (value 10), and its EXIT reports the 5 min
 * degraded wait; the 11th crash reports no second DEGRADED. The hub is
 * still restarted after every wait: no manual step is ever needed. */
static void test_srs08_degraded_reported_once(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_event exit_event = {0};
    uint64_t now_ms = START_MS;
    setup_hub_only(&supervisor, &fake);

    /* Invariant: the hub is running and has failed (failure_number - 1)
     * times in a row. */
    for (uint32_t failure_number = 1; failure_number <= GT_SUP_DEGRADED_AFTER + 1u;
         failure_number++) {
        now_ms += 10u;
        size_t event_count = crash_hub(&supervisor, &fake, CRASH_EXIT_CODE, now_ms,
                                       events, &exit_event);
        CHECK_EQ(exit_event.value, gt_sup_backoff_ms(failure_number));

        const gt_sup_event *degraded_event =
            find_event(events, event_count, GT_SUP_EV_DEGRADED, GT_CHILD_HUB);
        if (failure_number == GT_SUP_DEGRADED_AFTER) {
            CHECK(degraded_event != NULL);
            CHECK_EQ(exit_event.value, GT_SUP_DEGRADED_RETRY_MS);
            if (degraded_event != NULL) {
                CHECK_EQ(degraded_event->value, GT_SUP_DEGRADED_AFTER);
            }
        } else {
            CHECK(degraded_event == NULL);
        }

        now_ms += exit_event.value;
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    }
}

/* ---- SRS-09: 60 s healthy resets the failure count ----
 * The hub crashes three times in a row (3 failures), then its fourth run
 * beats every second. At fork + 59999 the count is still 3; at fork +
 * 60000 it is back to 0, so its next crash waits only 1000 ms again
 * instead of 8000. */
static void test_srs09_healthy_60s_resets(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    gt_sup_event exit_event = {0};
    uint64_t now_ms = setup_hub_only(&supervisor, &fake);

    /* Invariant: the hub is running and has failed crash_index times. */
    for (int crash_index = 0; crash_index < 3; crash_index++) {
        crash_hub(&supervisor, &fake, CRASH_EXIT_CODE, now_ms, events, &exit_event);
        now_ms += exit_event.value;
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        now_ms += 100u;
    }
    const uint64_t fork_ms = supervisor.children[GT_CHILD_HUB].last_fork_ms;
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].failures, 3u);

    /* Invariant: the hub has beaten every second since fork_ms, and every
     * step so far reported nothing. */
    for (now_ms = fork_ms + 1000u; now_ms < fork_ms + GT_SUP_HEALTHY_RESET_MS; now_ms += 1000u) {
        CHECK_EQ(beat_with_stall(&supervisor, GT_CHILD_HUB, 0, now_ms), 1);
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 0u);
    }
    CHECK_EQ(gt_sup_step(&supervisor, fork_ms + GT_SUP_HEALTHY_RESET_MS - 1u, events,
                         GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].failures, 3u);

    CHECK_EQ(beat_with_stall(&supervisor, GT_CHILD_HUB, 0, fork_ms + GT_SUP_HEALTHY_RESET_MS), 1);
    CHECK_EQ(gt_sup_step(&supervisor, fork_ms + GT_SUP_HEALTHY_RESET_MS, events,
                         GT_SUP_STEP_EVENTS_MAX), 0u);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].failures, 0u);

    crash_hub(&supervisor, &fake, CRASH_EXIT_CODE, fork_ms + GT_SUP_HEALTHY_RESET_MS + 100u,
              events, &exit_event);
    CHECK_EQ(exit_event.value, GT_SUP_BACKOFF_MIN_MS);
}

/* ---- SRS-10: every exit in one pass is reaped ----
 * The hub and light exit before the same pass (on Linux their two
 * SIGCHLDs can merge into one wake-up), and so does a pid that belongs
 * to no child. One step reaps all three: one EXIT each for the hub and
 * light, nothing for the stranger, and nothing left queued. */
static void test_srs10_all_exits_reaped(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    const uint32_t unknown_pid = 999u;
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, HUB_PID, CRASH_EXIT_CODE, 0);
    fake_proc_push_exit(&fake, unknown_pid, 0, 0);
    fake_proc_push_exit(&fake, LIGHT_PID, CRASH_EXIT_CODE, 0);
    size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);

    CHECK_EQ(event_count, 2u);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_HUB) != NULL);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_LIGHT) != NULL);
    CHECK_EQ(fake.next_exit_to_reap, fake.exit_count);
    CHECK_EQ(supervisor.children[GT_CHILD_STORAGE].watch.pid, STORAGE_PID);
    CHECK_EQ(supervisor.children[GT_CHILD_SOIL].watch.pid, SOIL_PID);
}

/* ---- SRS-11: an exit that doesn't fit waits, not lost ----
 * The hub and light have both exited, but the step has room for only 3
 * events: enough for one exit's EXIT / START_FAILED / DEGRADED, not two.
 * The first step reaps the hub only and leaves light's exit queued (in
 * Linux it stays a zombie until the next waitpid). The next step reaps
 * light. Both EXITs are reported; neither is lost. */
static void test_srs11_exit_waits_for_room(void)
{
    const size_t small_capacity = 3;
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, HUB_PID, CRASH_EXIT_CODE, 0);
    fake_proc_push_exit(&fake, LIGHT_PID, CRASH_EXIT_CODE, 0);

    size_t event_count = gt_sup_step(&supervisor, now_ms, events, small_capacity);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_HUB) != NULL);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_LIGHT) == NULL);
    CHECK_EQ(fake.next_exit_to_reap, 1);
    CHECK_EQ(supervisor.children[GT_CHILD_LIGHT].watch.pid, LIGHT_PID);

    event_count = gt_sup_step(&supervisor, now_ms + 10u, events, small_capacity);
    CHECK(find_event(events, event_count, GT_SUP_EV_EXIT, GT_CHILD_LIGHT) != NULL);
    CHECK_EQ(fake.next_exit_to_reap, 2);
}

/* ---- SRS-12: 10 spawn errors in a row are DEGRADED too ----
 * The hub can't even be created (fork fails) 10 times in a row. Spawn
 * errors count as failures just like crashes, so the 10th attempt reports
 * DEGRADED (value 10) next to its SPAWN_ERROR, and the 9 before it don't.
 * The 11th attempt, once fork works again, starts the hub. */
static void test_srs12_spawn_errors_degrade(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t now_ms = START_MS;
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);
    fake.fail_spawns = (int)GT_SUP_DEGRADED_AFTER;

    /* Invariant: the hub has failed to spawn (failure_number - 1) times. */
    for (uint32_t failure_number = 1; failure_number <= GT_SUP_DEGRADED_AFTER; failure_number++) {
        size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);
        const gt_sup_event *spawn_error =
            find_event(events, event_count, GT_SUP_EV_SPAWN_ERROR, GT_CHILD_HUB);
        const gt_sup_event *degraded_event =
            find_event(events, event_count, GT_SUP_EV_DEGRADED, GT_CHILD_HUB);
        CHECK(spawn_error != NULL);
        if (failure_number == GT_SUP_DEGRADED_AFTER) {
            CHECK(degraded_event != NULL);
            if (degraded_event != NULL) {
                CHECK_EQ(degraded_event->value, GT_SUP_DEGRADED_AFTER);
            }
        } else {
            CHECK(degraded_event == NULL);
        }
        if (spawn_error == NULL) {
            return;   /* no wait to follow; the CHECK above already failed */
        }
        now_ms += spawn_error->value;
    }

    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
}

/* ---- SRS-13: every child is timed out and replaced ----
 * For each of storage, hub, light, soil, the notifier and the web
 * dashboard in turn (each on a fresh supervisor): that child stops beating
 * while the other five keep on.
 * At last beat + 4999 nothing happens; at + 5000 one TIMEOUT for that
 * child and one SIGKILL to its pid, and no other child is touched. Once
 * reaped, it starts again 1 s later with the same argv and a new pid.
 * SRS-03 shows this for light only; this proves no child is left out. */
static void test_srs13_every_child_watched(void)
{
    /* Each child's argv and bring-up pid, indexed by gt_child_id (entry 0
     * unused, like gt_supervisor's children array). */
    char *const *const argv_for_child[GT_CHILD_COUNT + 1] = {
        NULL, STORAGE_ARGV, HUB_ARGV, LIGHT_ARGV, SOIL_ARGV, NOTIFY_ARGV, WEB_ARGV };
    const uint32_t pid_for_child[GT_CHILD_COUNT + 1] = {
        0u, STORAGE_PID, HUB_PID, LIGHT_PID, SOIL_PID, NOTIFY_PID, WEB_PID };

    /* Invariant: every child before silent_child_id was killed on time
     * and replaced. */
    for (uint8_t silent_child_id = GT_CHILD_STORAGE; silent_child_id <= GT_CHILD_COUNT;
         silent_child_id++) {
        gt_supervisor supervisor;
        fake_proc fake;
        gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
        uint64_t last_beat_ms = setup_all_running(&supervisor, &fake);
        uint64_t kill_ms = last_beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS;

        run_quietly(&supervisor, silent_child_id, last_beat_ms, kill_ms);
        beat_all_except(&supervisor, silent_child_id, kill_ms - 1u);
        CHECK_EQ(gt_sup_step(&supervisor, kill_ms - 1u, events, GT_SUP_STEP_EVENTS_MAX), 0u);
        CHECK_EQ(fake.kill_calls, 0);

        beat_all_except(&supervisor, silent_child_id, kill_ms);
        CHECK_EQ(gt_sup_step(&supervisor, kill_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        CHECK_EQ(events[0].kind, GT_SUP_EV_TIMEOUT);
        CHECK_EQ(events[0].child_id, silent_child_id);
        CHECK_EQ(events[0].pid, pid_for_child[silent_child_id]);
        CHECK_EQ(fake.kill_calls, 1);
        CHECK_EQ(fake.killed_pid[0], pid_for_child[silent_child_id]);
        CHECK_EQ(fake.killed_signal[0], SIGKILL);

        uint64_t reap_ms = kill_ms + 100u;
        fake_proc_push_exit(&fake, pid_for_child[silent_child_id], 0, SIGKILL);
        beat_all_except(&supervisor, silent_child_id, reap_ms);
        CHECK_EQ(gt_sup_step(&supervisor, reap_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);
        CHECK_EQ(events[0].child_id, silent_child_id);
        CHECK_EQ(events[0].killed_by_supervisor, 1);
        CHECK_EQ(events[0].value, GT_SUP_BACKOFF_MIN_MS);

        uint64_t restart_ms = reap_ms + GT_SUP_BACKOFF_MIN_MS;
        beat_all_except(&supervisor, silent_child_id, restart_ms);
        CHECK_EQ(gt_sup_step(&supervisor, restart_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
        CHECK_EQ(events[0].kind, GT_SUP_EV_START);
        CHECK_EQ(events[0].child_id, silent_child_id);
        CHECK_EQ(events[0].pid, FIRST_RESTART_PID);
        CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT + 1);
        CHECK(fake.spawned_argv[GT_CHILD_COUNT] == argv_for_child[silent_child_id]);
        CHECK_EQ(fake.kill_calls, 1);
    }
}

/* ---- SRS-14: a restart ignores the old pid's beats ----
 * The hub crashes and is restarted with a new pid. A late beat from the
 * old pid (still sitting in sup.sock) is dropped, so it can't keep the
 * new hub alive: if the new hub stays silent it is not killed at its
 * fork + 4999, and is killed (TIMEOUT, new pid) at fork + 5000. SDL-04
 * shows the drop on a bare watch; this shows it through gt_sup_step. */
static void test_srs14_restart_ignores_old_pid(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t crash_ms = setup_all_running(&supervisor, &fake);

    fake_proc_push_exit(&fake, HUB_PID, CRASH_EXIT_CODE, 0);
    CHECK_EQ(gt_sup_step(&supervisor, crash_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_EXIT);

    uint64_t fork_ms = crash_ms + GT_SUP_BACKOFF_MIN_MS;
    beat_all_except(&supervisor, 0, fork_ms);
    CHECK_EQ(gt_sup_step(&supervisor, fork_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].pid, FIRST_RESTART_PID);

    gt_hb old_pid_beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_HUB, .pid = HUB_PID,
                           .progress = 1, .stall_ms = 0 };
    CHECK_EQ(gt_sup_beat(&supervisor, &old_pid_beat, fork_ms + 100u), 0);
    CHECK_EQ(supervisor.children[GT_CHILD_HUB].watch.has_beaten, 0);

    uint64_t kill_ms = fork_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS;
    run_quietly(&supervisor, GT_CHILD_HUB, fork_ms, kill_ms);
    beat_all_except(&supervisor, GT_CHILD_HUB, kill_ms - 1u);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms - 1u, events, GT_SUP_STEP_EVENTS_MAX), 0u);

    beat_all_except(&supervisor, GT_CHILD_HUB, kill_ms);
    CHECK_EQ(gt_sup_step(&supervisor, kill_ms, events, GT_SUP_STEP_EVENTS_MAX), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_TIMEOUT);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, FIRST_RESTART_PID);
    CHECK_EQ(fake.kill_calls, 1);
    CHECK_EQ(fake.killed_pid[0], FIRST_RESTART_PID);
}

/* How long SRS-15 runs, how often it steps, and the most hub restarts
 * DESIGN.md's Evaluation plan ("No restart storm") allows in that time. */
#define STORM_RUN_MS      600000u
#define STORM_STEP_MS     100u
#define STORM_MAX_STARTS  25

/* ---- SRS-15: a crash loop starts <= 25 times in 10 min ----
 * The hub exits with code 1 the moment it starts, every time; the other
 * four keep beating. gt_sup_step runs every 100 ms for 10 simulated
 * minutes. Every restart comes no sooner than the wait its EXIT reported,
 * and within one step after it; there are at most 25 restarts; the hub
 * reaches the degraded state, reported exactly once; and no other child
 * is ever stopped or restarted. SBO-07 proves the same bound from the
 * backoff numbers alone; this proves gt_sup_step really waits them. */
static void test_srs15_crash_loop_bounded(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    uint64_t loop_start_ms = setup_all_running(&supervisor, &fake);

    int hub_starts = 0;
    int degraded_reports = 0;
    int other_child_events = 0;
    int restart_too_early = 0;
    int restart_too_late = 0;
    uint64_t last_exit_ms = 0;
    uint32_t last_wait_ms = 0;

    fake_proc_push_exit(&fake, HUB_PID, CRASH_EXIT_CODE, 0);
    /* Invariant: every event reported before now_ms has been counted, and
     * every hub started before now_ms has had its exit queued. */
    for (uint64_t now_ms = loop_start_ms; now_ms < loop_start_ms + STORM_RUN_MS;
         now_ms += STORM_STEP_MS) {
        beat_all_except(&supervisor, GT_CHILD_HUB, now_ms);
        size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);

        /* Invariant: events[0..event_index-1] have been counted. */
        for (size_t event_index = 0; event_index < event_count; event_index++) {
            const gt_sup_event *event = &events[event_index];
            if (event->child_id != GT_CHILD_HUB) {
                other_child_events++;
            } else if (event->kind == GT_SUP_EV_EXIT) {
                last_exit_ms = now_ms;
                last_wait_ms = event->value;
            } else if (event->kind == GT_SUP_EV_DEGRADED) {
                degraded_reports++;
            } else if (event->kind == GT_SUP_EV_START) {
                hub_starts++;
                uint64_t waited_ms = now_ms - last_exit_ms;
                if (waited_ms < last_wait_ms) {
                    restart_too_early++;
                }
                if (waited_ms >= (uint64_t)last_wait_ms + STORM_STEP_MS) {
                    restart_too_late++;
                }
                fake_proc_push_exit(&fake, event->pid, CRASH_EXIT_CODE, 0);
            }
        }
    }

    CHECK(hub_starts > 0);
    CHECK(hub_starts <= STORM_MAX_STARTS);
    CHECK_EQ(restart_too_early, 0);
    CHECK_EQ(restart_too_late, 0);
    CHECK_EQ(degraded_reports, 1);
    CHECK(gt_sup_is_degraded(supervisor.children[GT_CHILD_HUB].failures));
    CHECK_EQ(other_child_events, 0);
    CHECK_EQ(fake.kill_calls, 0);
    CHECK_EQ(fake.spawn_count, GT_CHILD_COUNT + hub_starts);
}

static const test_case_t tests[] = {
    {"SRS-01", "a crashed hub restarts alone, after 1 s", test_srs01_crash_restarts_alone},
    {"SRS-02", "crashes in a row wait 1, 2, then 4 s", test_srs02_backoff_grows},
    {"SRS-03", "a silent child is killed once, then replaced",
     test_srs03_timeout_kill_then_restart},
    {"SRS-04", "stalled storage is killed as STALLED", test_srs04_stalled_storage_killed},
    {"SRS-05", "unkillable child reported, never replaced", test_srs05_unkillable_reported},
    {"SRS-06", "an outside SIGKILL isn't the supervisor's", test_srs06_external_sigkill},
    {"SRS-07", "exit 127 or a quick exit is a failed start", test_srs07_failed_start_reported},
    {"SRS-08", "the 10th failure in a row is DEGRADED, once",
     test_srs08_degraded_reported_once},
    {"SRS-09", "60 s healthy resets the failure count", test_srs09_healthy_60s_resets},
    {"SRS-10", "every exit in one pass is reaped", test_srs10_all_exits_reaped},
    {"SRS-11", "an exit that doesn't fit waits, not lost", test_srs11_exit_waits_for_room},
    {"SRS-12", "10 spawn errors in a row are DEGRADED too", test_srs12_spawn_errors_degrade},
    {"SRS-13", "every child is timed out and replaced", test_srs13_every_child_watched},
    {"SRS-14", "a restart ignores the old pid's beats", test_srs14_restart_ignores_old_pid},
    {"SRS-15", "a crash loop starts <= 25 times in 10 min", test_srs15_crash_loop_bounded},
};

int main(void)
{
    return RUN_TESTS(tests);
}
