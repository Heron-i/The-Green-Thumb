/* Unit tests for the supervisor's heartbeat deadlines (src/supervisor/supervisor.c):
 * gt_sup_watch_start, gt_sup_watch_beat and gt_sup_watch_check.
 *
 * Purpose: prove the supervisor tells a working child from a hung one the
 * way DESIGN.md's Failure-mode table says: a child that sends no beat for
 * 5 s (including its first 5 s after fork) is TIMEOUT, storage whose
 * flush thread hasn't finished a pass for over 30 s is STALLED, and a
 * beat from a killed child's old pid never keeps its replacement alive.
 * Time is passed in, so nothing sleeps; no processes or sockets. Run
 * under make test / asan / memcheck. Implements SDL-01 through SDL-09.
 *
 * What these tests cannot prove: that the supervisor checks often enough
 * or actually kills the child. Those arrive with reaping and restarts
 * (step E5) and the on-Pi SIGSTOP check (step E10). */
#include <stdint.h>

#include "check.h"
#include "heartbeat.h"
#include "supervisor.h"

/* Arbitrary times and pids. FORK_MS isn't 0, so a watch that forgot to
 * record the fork time (and kept 0) would time out early and fail. */
#define FORK_MS   100000u
#define CHILD_PID 4242u   /* the child the watch is watching */
#define OLD_PID   4141u   /* the child before it, killed and reaped */

/* A decoded beat from `pid` as the given child. */
static gt_hb make_beat(uint8_t child_id, uint32_t pid, uint32_t progress, uint32_t stall_ms)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = child_id, .pid = pid,
                   .progress = progress, .stall_ms = stall_ms };
    return beat;
}

/* ---- SDL-01: a zeroed watch is not running ----
 * `= {0}` fills the whole struct with zeros: pid 0, so no child. It
 * reports NOT_RUNNING (no kill for a child that doesn't exist) and drops
 * a beat, whatever pid the beat carries. */
static void test_sdl01_zeroed_watch_not_running(void)
{
    gt_sup_watch watch = {0};
    gt_hb beat = make_beat(GT_CHILD_HUB, CHILD_PID, 1, 0);

    CHECK_EQ(gt_sup_watch_check(&watch, FORK_MS), GT_SUP_NOT_RUNNING);
    CHECK_EQ(gt_sup_watch_beat(&watch, &beat, FORK_MS), 0);
    CHECK_EQ(watch.has_beaten, 0);
}

/* ---- SDL-02: a new child gets 5 s for its first beat ----
 * Right after fork the child hasn't beaten yet but is HEALTHY; at
 * 4999 ms still HEALTHY; at exactly 5000 ms with no beat, TIMEOUT. */
static void test_sdl02_fork_grace_5s(void)
{
    gt_sup_watch watch = {0};
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(watch.pid, CHILD_PID);
    CHECK_EQ(watch.has_beaten, 0);
    CHECK_EQ(gt_sup_watch_check(&watch, FORK_MS), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_check(&watch, FORK_MS + 4999u), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_check(&watch, FORK_MS + GT_SUP_HEARTBEAT_TIMEOUT_MS),
             GT_SUP_TIMEOUT);
}

/* ---- SDL-03: a beat restarts the 5 s window ----
 * A beat from the current pid 3 s after fork is accepted, records
 * has_beaten, progress and stall_ms, and moves the deadline to 5 s after
 * the beat: HEALTHY at beat + 4999, TIMEOUT at beat + 5000. */
static void test_sdl03_beat_restarts_window(void)
{
    const uint64_t beat_ms = FORK_MS + 3000u;
    gt_sup_watch watch = {0};
    gt_hb beat = make_beat(GT_CHILD_LIGHT, CHILD_PID, 77, 0);
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(gt_sup_watch_beat(&watch, &beat, beat_ms), 1);
    CHECK_EQ(watch.has_beaten, 1);
    CHECK_EQ(watch.progress, 77u);
    CHECK_EQ(watch.stall_ms, 0u);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms + 4999u), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS),
             GT_SUP_TIMEOUT);
}

/* ---- SDL-04: a beat from an old pid is dropped ----
 * The killed child's last beat can still be in sup.sock when its
 * replacement starts. It is dropped and changes nothing: no has_beaten,
 * no progress, and the deadline stays at fork + 5 s, so a hung
 * replacement can't be kept alive by its predecessor's beats. */
static void test_sdl04_old_pid_beat_dropped(void)
{
    gt_sup_watch watch = {0};
    gt_hb old_beat = make_beat(GT_CHILD_HUB, OLD_PID, 500, 0);
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(gt_sup_watch_beat(&watch, &old_beat, FORK_MS + 3000u), 0);
    CHECK_EQ(watch.has_beaten, 0);
    CHECK_EQ(watch.progress, 0u);
    CHECK_EQ(gt_sup_watch_check(&watch, FORK_MS + GT_SUP_HEARTBEAT_TIMEOUT_MS),
             GT_SUP_TIMEOUT);
}

/* ---- SDL-05: storage over 30 s stalled is STALLED ----
 * Storage keeps beating from its rx thread while its flush thread sits in
 * a slow fsync(). stall_ms of exactly 30000 is still allowed (HEALTHY);
 * 30001 is STALLED. Both are checked right after the beat, so the 5 s
 * timeout can't be what decides. */
static void test_sdl05_stall_over_30s(void)
{
    const uint64_t beat_ms = FORK_MS + 1000u;
    gt_sup_watch watch = {0};
    gt_hb slow_beat = make_beat(GT_CHILD_STORAGE, CHILD_PID, 900, GT_SUP_STALL_MAX_MS);
    gt_hb stalled_beat = make_beat(GT_CHILD_STORAGE, CHILD_PID, 900, GT_SUP_STALL_MAX_MS + 1u);
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(gt_sup_watch_beat(&watch, &slow_beat, beat_ms), 1);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms), GT_SUP_HEALTHY);

    CHECK_EQ(gt_sup_watch_beat(&watch, &stalled_beat, beat_ms + 1000u), 1);
    CHECK_EQ(watch.stall_ms, GT_SUP_STALL_MAX_MS + 1u);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms + 1000u), GT_SUP_STALLED);
}

/* ---- SDL-06: silence after a stalled beat is TIMEOUT ----
 * Storage's last beat said "stalled", then the beats stopped too. The
 * whole process is hung, not just its flush thread, so the verdict is
 * TIMEOUT (logged as heartbeat_timeout), not STALLED. */
static void test_sdl06_silence_beats_stall(void)
{
    const uint64_t beat_ms = FORK_MS + 1000u;
    gt_sup_watch watch = {0};
    gt_hb stalled_beat = make_beat(GT_CHILD_STORAGE, CHILD_PID, 900, GT_SUP_STALL_MAX_MS + 1u);
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(gt_sup_watch_beat(&watch, &stalled_beat, beat_ms), 1);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS),
             GT_SUP_TIMEOUT);
}

/* ---- SDL-07: an earlier now_ms is not a timeout ----
 * The supervisor reads the clock once per pass, so a beat handled in the
 * same pass can carry a later time than a check that uses the pass's
 * start time. Unsigned subtraction (now - last) would then wrap to about
 * 1.8e19 ms and look like a timeout. One ms and 1000 ms before the beat
 * must both be HEALTHY. */
static void test_sdl07_earlier_now_no_timeout(void)
{
    const uint64_t beat_ms = FORK_MS + 2000u;
    gt_sup_watch watch = {0};
    gt_hb beat = make_beat(GT_CHILD_SOIL, CHILD_PID, 3, 0);
    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);

    CHECK_EQ(gt_sup_watch_beat(&watch, &beat, beat_ms), 1);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms - 1u), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_check(&watch, beat_ms - 1000u), GT_SUP_HEALTHY);
}

/* ---- SDL-08: a restart forgets the old child ----
 * Storage (OLD_PID) beat with a stall, was killed, and was restarted as
 * CHILD_PID 10 s later. After gt_sup_watch_start: the old pid's beats are
 * dropped, has_beaten / progress / stall_ms are cleared (so the old stall
 * can't make the new child STALLED), and the 5 s grace runs from the new
 * fork, not from the old child's last beat. */
static void test_sdl08_restart_forgets_old_child(void)
{
    const uint64_t restart_ms = FORK_MS + 10000u;
    gt_sup_watch watch = {0};
    gt_hb old_beat = make_beat(GT_CHILD_STORAGE, OLD_PID, 900, GT_SUP_STALL_MAX_MS + 1u);
    gt_sup_watch_start(&watch, OLD_PID, FORK_MS);
    CHECK_EQ(gt_sup_watch_beat(&watch, &old_beat, FORK_MS + 1000u), 1);

    gt_sup_watch_start(&watch, CHILD_PID, restart_ms);

    CHECK_EQ(watch.pid, CHILD_PID);
    CHECK_EQ(watch.has_beaten, 0);
    CHECK_EQ(watch.progress, 0u);
    CHECK_EQ(watch.stall_ms, 0u);
    CHECK_EQ(gt_sup_watch_check(&watch, restart_ms), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_beat(&watch, &old_beat, restart_ms + 100u), 0);
    CHECK_EQ(gt_sup_watch_check(&watch, restart_ms + 4999u), GT_SUP_HEALTHY);
    CHECK_EQ(gt_sup_watch_check(&watch, restart_ms + GT_SUP_HEARTBEAT_TIMEOUT_MS),
             GT_SUP_TIMEOUT);
}

/* ---- SDL-09: NULL arguments are safe ----
 * start(NULL) does nothing (and doesn't crash), beat with a NULL watch or
 * beat returns 0, and check(NULL) is NOT_RUNNING. A NULL beat also leaves
 * a running watch unchanged. */
static void test_sdl09_null_args(void)
{
    gt_sup_watch watch = {0};
    gt_hb beat = make_beat(GT_CHILD_HUB, CHILD_PID, 1, 0);

    gt_sup_watch_start(NULL, CHILD_PID, FORK_MS);
    CHECK_EQ(gt_sup_watch_beat(NULL, &beat, FORK_MS), 0);
    CHECK_EQ(gt_sup_watch_check(NULL, FORK_MS), GT_SUP_NOT_RUNNING);

    gt_sup_watch_start(&watch, CHILD_PID, FORK_MS);
    CHECK_EQ(gt_sup_watch_beat(&watch, NULL, FORK_MS + 1000u), 0);
    CHECK_EQ(watch.has_beaten, 0);
}

static const test_case_t tests[] = {
    {"SDL-01", "a zeroed watch is not running", test_sdl01_zeroed_watch_not_running},
    {"SDL-02", "a new child gets 5 s for its first beat", test_sdl02_fork_grace_5s},
    {"SDL-03", "a beat restarts the 5 s window", test_sdl03_beat_restarts_window},
    {"SDL-04", "a beat from an old pid is dropped", test_sdl04_old_pid_beat_dropped},
    {"SDL-05", "storage over 30 s stalled is STALLED", test_sdl05_stall_over_30s},
    {"SDL-06", "silence after a stalled beat is TIMEOUT", test_sdl06_silence_beats_stall},
    {"SDL-07", "an earlier now_ms is not a timeout", test_sdl07_earlier_now_no_timeout},
    {"SDL-08", "a restart forgets the old child", test_sdl08_restart_forgets_old_child},
    {"SDL-09", "NULL arguments are safe", test_sdl09_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
