/* Unit tests for the supervisor's start order (src/supervisor/supervisor.c):
 * gt_sup_init, gt_sup_add_child, gt_sup_beat and gt_sup_step.
 *
 * Purpose: prove the supervisor brings the system up in dependency order
 * (storage, hub, light, soil; DESIGN.md Mechanism E "Entire system must
 * recover after reboot"), starting each child only once the one before it
 * has sent its first beat or has been up for 5 s, skipping children that
 * aren't registered, and retrying a failed spawn after the backoff. Runs
 * against tests/fake_proc.h, so there are no real processes; time is
 * passed in, so nothing sleeps. Run under make test / asan / memcheck.
 * Implements SST-01 through SST-11.
 *
 * What these tests cannot prove: that a real fork / exec starts the
 * program (step E5), or what happens when a running child exits or hangs
 * (step E4b). */
#include <stddef.h>
#include <stdint.h>

#include "check.h"
#include "fake_proc.h"
#include "heartbeat.h"
#include "supervisor.h"

/* Each child's command line. The fake never runs them; tests compare the
 * pointer the fake was given with these, to see which child was started. */
static char *const STORAGE_ARGV[] = { "storage_main", "/var/lib/plantpi", "/run/plantpi/storage.sock", NULL };
static char *const HUB_ARGV[]     = { "hub_main", "/run/plantpi/hub.sock", "/run/plantpi/storage.sock", NULL };
static char *const LIGHT_ARGV[]   = { "light_sensor", "/run/plantpi/hub.sock", NULL };
static char *const SOIL_ARGV[]    = { "soil_sensor", "/run/plantpi/hub.sock", NULL };
static char *const NOTIFY_ARGV[]  = { "plant_notify", "/var/lib/plantpi", "/var/lib/plantpi-notify", NULL };

/* Arbitrary supervisor start time (not 0, so a forgotten time shows). */
#define START_MS 50000u

/* Room for every event one step can produce in these tests. */
#define EVENT_CAPACITY 16u

/* A fresh supervisor on a fresh fake, with all four children registered. */
static void setup_all_children(gt_supervisor *supervisor, fake_proc *fake)
{
    gt_sup_init(supervisor, fake_proc_ops(fake), fake);
    CHECK_EQ(gt_sup_add_child(supervisor, GT_CHILD_STORAGE, STORAGE_ARGV), GT_OK);
    CHECK_EQ(gt_sup_add_child(supervisor, GT_CHILD_HUB, HUB_ARGV), GT_OK);
    CHECK_EQ(gt_sup_add_child(supervisor, GT_CHILD_LIGHT, LIGHT_ARGV), GT_OK);
    CHECK_EQ(gt_sup_add_child(supervisor, GT_CHILD_SOIL, SOIL_ARGV), GT_OK);
}

/* Send a beat from the child's current pid, as a running child would.
 * Returns gt_sup_beat's answer (1 accepted, 0 dropped). */
static int beat_from(gt_supervisor *supervisor, uint8_t child_id, uint64_t now_ms)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = child_id,
                   .pid = supervisor->children[child_id].watch.pid,
                   .progress = 1, .stall_ms = 0 };
    return gt_sup_beat(supervisor, &beat, now_ms);
}

/* 1 if events[0..event_count-1] holds an event of `kind` for `child_id`.
 * For steps where other events (from later steps, e.g. E4b's kills) may
 * appear alongside the one a test is about. */
static int has_event(const gt_sup_event events[], size_t event_count,
                     gt_sup_event_kind kind, uint8_t child_id)
{
    for (size_t event_index = 0; event_index < event_count; event_index++) {
        if (events[event_index].kind == kind && events[event_index].child_id == child_id) {
            return 1;
        }
    }
    return 0;
}

/* ---- SST-01: an empty supervisor starts nothing ----
 * Right after init no child is registered, so a step spawns nothing and
 * reports no events. */
static void test_sst01_empty_starts_nothing(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(fake.spawn_calls, 0);
}

/* ---- SST-02: add_child rejects bad registrations ----
 * child_id 0 and 6 (outside 1..5), a NULL argv and a NULL supervisor are
 * GT_ERR_INVAL. Registering storage twice is too, and the second call
 * doesn't replace the first argv. */
static void test_sst02_add_child_rejects_bad(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);

    CHECK_EQ(gt_sup_add_child(&supervisor, (gt_child_id)0, STORAGE_ARGV), GT_ERR_INVAL);
    CHECK_EQ(gt_sup_add_child(&supervisor, (gt_child_id)(GT_CHILD_COUNT + 1), STORAGE_ARGV),
             GT_ERR_INVAL);
    CHECK_EQ(gt_sup_add_child(&supervisor, GT_CHILD_HUB, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_sup_add_child(NULL, GT_CHILD_HUB, HUB_ARGV), GT_ERR_INVAL);

    CHECK_EQ(gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV), GT_OK);
    CHECK_EQ(gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, HUB_ARGV), GT_ERR_INVAL);
    CHECK(supervisor.children[GT_CHILD_STORAGE].argv == STORAGE_ARGV);
    CHECK(supervisor.children[GT_CHILD_HUB].argv == NULL);
}

/* ---- SST-03: the first step starts storage only ----
 * With all four registered, the first step spawns storage with its own
 * argv and reports one START event with the new pid. Its watch starts
 * now, so its 5 s grace runs from this step. A second step with no beat
 * yet starts nothing more: the hub waits for storage. */
static void test_sst03_first_step_starts_storage(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    setup_all_children(&supervisor, &fake);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    CHECK_EQ(events[0].pid, FAKE_PROC_FIRST_PID);
    CHECK_EQ(fake.spawn_count, 1);
    CHECK(fake.spawned_argv[0] == STORAGE_ARGV);

    const gt_sup_watch *storage_watch = &supervisor.children[GT_CHILD_STORAGE].watch;
    CHECK_EQ(storage_watch->pid, FAKE_PROC_FIRST_PID);
    CHECK_EQ(storage_watch->last_alive_ms, (uint64_t)START_MS);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 100u, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(fake.spawn_calls, 1);
}

/* ---- SST-04: the hub starts after storage's first beat ----
 * Storage beats 300 ms after it starts. A step at +200 (before the beat)
 * starts nothing; the step at +300 (after it) starts the hub, as pid
 * 1001, with the hub's argv. */
static void test_sst04_hub_after_storage_beat(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    setup_all_children(&supervisor, &fake);
    gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 200u, events, EVENT_CAPACITY), 0u);

    CHECK_EQ(beat_from(&supervisor, GT_CHILD_STORAGE, START_MS + 300u), 1);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 300u, events, EVENT_CAPACITY), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_HUB);
    CHECK_EQ(events[0].pid, FAKE_PROC_FIRST_PID + 1u);
    CHECK(fake.spawned_argv[1] == HUB_ARGV);
}

/* ---- SST-05: with no beat, the hub starts after 5 s ----
 * Storage never beats (e.g. stuck in its 120 s clock wait before the
 * beat was wired in). The hub isn't held up for ever: at +4999 nothing
 * starts, at exactly +5000 the hub does. (At +5000 storage has also gone
 * 5 s without a beat; from step E4b that step kills it too, so this test
 * looks for the hub's START rather than counting events.) */
static void test_sst05_hub_after_5s_without_beat(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    setup_all_children(&supervisor, &fake);
    gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 4999u, events, EVENT_CAPACITY), 0u);
    size_t event_count = gt_sup_step(&supervisor, START_MS + GT_SUP_READY_AFTER_MS,
                                     events, EVENT_CAPACITY);
    CHECK(has_event(events, event_count, GT_SUP_EV_START, GT_CHILD_HUB));
    CHECK(fake.spawned_argv[1] == HUB_ARGV);
}

/* ---- SST-06: full order storage, hub, light, soil ----
 * Each child beats 100 ms after it starts, and each beat lets the next
 * child start on the following step. Exactly four spawns happen, in
 * dependency order, and once all four run, further steps start nothing
 * (a running child is never spawned twice). */
static void test_sst06_full_start_order(void)
{
    const uint8_t start_order[] = { GT_CHILD_STORAGE, GT_CHILD_HUB, GT_CHILD_LIGHT, GT_CHILD_SOIL };
    char *const *const expected_argv[] = { STORAGE_ARGV, HUB_ARGV, LIGHT_ARGV, SOIL_ARGV };
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    uint64_t now_ms = START_MS;
    setup_all_children(&supervisor, &fake);

    /* Invariant: the children before order_index are running and have
     * beaten; this step starts start_order[order_index]. */
    for (size_t order_index = 0; order_index < 4; order_index++) {
        CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, EVENT_CAPACITY), 1u);
        CHECK_EQ(events[0].child_id, start_order[order_index]);
        now_ms += 100u;
        CHECK_EQ(beat_from(&supervisor, start_order[order_index], now_ms), 1);
    }

    CHECK_EQ(gt_sup_step(&supervisor, now_ms, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(fake.spawn_count, 4);
    for (size_t order_index = 0; order_index < 4; order_index++) {
        CHECK(fake.spawned_argv[order_index] == expected_argv[order_index]);
    }
}

/* Bring up whatever is registered, one child per step, each beating
 * 100 ms after it starts; stop after `start_count` starts. Returns the
 * time after the last beat. */
static uint64_t bring_up(gt_supervisor *supervisor, int start_count)
{
    gt_sup_event events[EVENT_CAPACITY];
    uint64_t now_ms = START_MS;

    /* Invariant: `started` children are running and have beaten. */
    for (int started = 0; started < start_count; started++) {
        CHECK_EQ(gt_sup_step(supervisor, now_ms, events, EVENT_CAPACITY), 1u);
        now_ms += 100u;
        CHECK_EQ(beat_from(supervisor, events[0].child_id, now_ms), 1);
    }
    return now_ms;
}

/* ---- SST-07: unregistered children are skipped ----
 * A run without the soil sensor: storage, hub and light start, and once
 * light has beaten nothing else starts. A run without the light sensor:
 * soil starts straight after the hub, not held up by the missing light. */
static void test_sst07_unregistered_skipped(void)
{
    gt_sup_event events[EVENT_CAPACITY];

    gt_supervisor without_soil;
    fake_proc without_soil_fake;
    gt_sup_init(&without_soil, fake_proc_ops(&without_soil_fake), &without_soil_fake);
    gt_sup_add_child(&without_soil, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&without_soil, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(&without_soil, GT_CHILD_LIGHT, LIGHT_ARGV);
    uint64_t after_light_ms = bring_up(&without_soil, 3);
    CHECK_EQ(gt_sup_step(&without_soil, after_light_ms, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(without_soil_fake.spawn_count, 3);
    CHECK(without_soil_fake.spawned_argv[2] == LIGHT_ARGV);

    gt_supervisor without_light;
    fake_proc without_light_fake;
    gt_sup_init(&without_light, fake_proc_ops(&without_light_fake), &without_light_fake);
    gt_sup_add_child(&without_light, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&without_light, GT_CHILD_HUB, HUB_ARGV);
    gt_sup_add_child(&without_light, GT_CHILD_SOIL, SOIL_ARGV);
    bring_up(&without_light, 3);
    CHECK_EQ(without_light_fake.spawn_count, 3);
    CHECK(without_light_fake.spawned_argv[2] == SOIL_ARGV);
}

/* ---- SST-08: a spawn error backs off 1 s, then retries ----
 * Storage's first spawn fails (as a failed fork would). That step reports
 * SPAWN_ERROR with pid 0 and counts one failure. At +999 there is no
 * retry (the 1 s backoff, gt_sup_backoff_ms(1)); at +1000 storage starts.
 * The hub never starts while storage isn't up. */
static void test_sst08_spawn_error_retries(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    setup_all_children(&supervisor, &fake);
    fake.fail_spawns = 1;

    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_SPAWN_ERROR);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    CHECK_EQ(events[0].pid, 0u);
    CHECK_EQ(supervisor.children[GT_CHILD_STORAGE].failures, 1u);
    CHECK_EQ(supervisor.children[GT_CHILD_STORAGE].watch.pid, 0u);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS + 999u, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(fake.spawn_calls, 1);

    CHECK_EQ(gt_sup_step(&supervisor, START_MS + GT_SUP_BACKOFF_MIN_MS, events, EVENT_CAPACITY),
             1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_STORAGE);
    CHECK_EQ(fake.spawn_count, 1);
    CHECK(fake.spawned_argv[0] == STORAGE_ARGV);
}

/* ---- SST-09: beats reach only the child they name ----
 * Storage and hub are registered, light isn't. Before any step, a beat
 * for storage is dropped (not started). After storage starts as pid 1000:
 * a beat naming the hub with storage's pid is dropped (the hub isn't
 * running), so is one for the unregistered light and ones with child_id
 * 0 or 6; storage's own beat is accepted and sets its has_beaten. */
static void test_sst09_beats_routed_by_child(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, STORAGE_ARGV);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, HUB_ARGV);

    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_STORAGE,
                   .pid = FAKE_PROC_FIRST_PID, .progress = 1, .stall_ms = 0 };
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS), 0);

    gt_sup_step(&supervisor, START_MS, events, EVENT_CAPACITY);

    beat.child_id = GT_CHILD_HUB;
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS + 100u), 0);
    beat.child_id = GT_CHILD_LIGHT;
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS + 100u), 0);
    beat.child_id = 0;
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS + 100u), 0);
    beat.child_id = GT_CHILD_COUNT + 1;
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS + 100u), 0);
    CHECK_EQ(supervisor.children[GT_CHILD_STORAGE].watch.has_beaten, 0);

    beat.child_id = GT_CHILD_STORAGE;
    CHECK_EQ(gt_sup_beat(&supervisor, &beat, START_MS + 100u), 1);
    CHECK_EQ(supervisor.children[GT_CHILD_STORAGE].watch.has_beaten, 1);
}

/* ---- SST-11: the notifier starts last, after soil ----
 * All five registered (the service with -N): each child beats 100 ms
 * after it starts. plant_notify is spawned fifth, only after soil has
 * beaten, with its own argv; then nothing more starts. It reads what the
 * others store, so it comes up once they are all running. */
static void test_sst11_notify_starts_last(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    setup_all_children(&supervisor, &fake);
    CHECK_EQ(gt_sup_add_child(&supervisor, GT_CHILD_NOTIFY, NOTIFY_ARGV), GT_OK);

    uint64_t after_soil_ms = bring_up(&supervisor, 4);
    CHECK_EQ(fake.spawn_count, 4);
    CHECK(fake.spawned_argv[3] == SOIL_ARGV);

    CHECK_EQ(gt_sup_step(&supervisor, after_soil_ms, events, EVENT_CAPACITY), 1u);
    CHECK_EQ(events[0].kind, GT_SUP_EV_START);
    CHECK_EQ(events[0].child_id, GT_CHILD_NOTIFY);
    CHECK(fake.spawned_argv[4] == NOTIFY_ARGV);
    CHECK_EQ(beat_from(&supervisor, GT_CHILD_NOTIFY, after_soil_ms + 100u), 1);
    CHECK_EQ(gt_sup_step(&supervisor, after_soil_ms + 100u, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(fake.spawn_count, 5);
}

/* ---- SST-10: NULL args and no event room are safe ----
 * init(NULL) and step(NULL) don't crash; beat with a NULL supervisor or
 * beat returns 0. A step with no events array, or with room for 0
 * events, returns 0 and starts nothing: every start must be reported, so
 * a start with nowhere to report it doesn't happen. */
static void test_sst10_null_and_no_room(void)
{
    gt_supervisor supervisor;
    fake_proc fake;
    gt_sup_event events[EVENT_CAPACITY];
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_STORAGE,
                   .pid = FAKE_PROC_FIRST_PID, .progress = 1, .stall_ms = 0 };

    gt_sup_init(NULL, fake_proc_ops(&fake), &fake);
    CHECK_EQ(gt_sup_step(NULL, START_MS, events, EVENT_CAPACITY), 0u);
    CHECK_EQ(gt_sup_beat(NULL, &beat, START_MS), 0);

    setup_all_children(&supervisor, &fake);
    CHECK_EQ(gt_sup_beat(&supervisor, NULL, START_MS), 0);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS, NULL, EVENT_CAPACITY), 0u);
    CHECK_EQ(gt_sup_step(&supervisor, START_MS, events, 0), 0u);
    CHECK_EQ(fake.spawn_calls, 0);
}

static const test_case_t tests[] = {
    {"SST-01", "an empty supervisor starts nothing", test_sst01_empty_starts_nothing},
    {"SST-02", "add_child rejects bad registrations", test_sst02_add_child_rejects_bad},
    {"SST-03", "the first step starts storage only", test_sst03_first_step_starts_storage},
    {"SST-04", "the hub starts after storage's first beat", test_sst04_hub_after_storage_beat},
    {"SST-05", "with no beat, the hub starts after 5 s", test_sst05_hub_after_5s_without_beat},
    {"SST-06", "full order storage, hub, light, soil", test_sst06_full_start_order},
    {"SST-07", "unregistered children are skipped", test_sst07_unregistered_skipped},
    {"SST-08", "a spawn error backs off 1 s, then retries", test_sst08_spawn_error_retries},
    {"SST-09", "beats reach only the child they name", test_sst09_beats_routed_by_child},
    {"SST-10", "NULL args and no event room are safe", test_sst10_null_and_no_room},
    {"SST-11", "the notifier starts last, after soil", test_sst11_notify_starts_last},
};

int main(void)
{
    return RUN_TESTS(tests);
}
