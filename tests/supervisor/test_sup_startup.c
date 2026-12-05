/* Unit tests for the supervisor's start-up descriptors
 * (src/supervisor/supervisor_startup.c): gt_sup_take_lock,
 * gt_sup_remove_stale_state, gt_sup_open_sup_sock, gt_sup_open_wake_pipes,
 * gt_sup_drain_wake_pipe and gt_sup_release_start_up.
 *
 * Purpose: prove the wake pipes are non-blocking and close-on-exec and can
 * be emptied, that sup.sock replaces a dead supervisor's leftover file and
 * is named in GT_SUP_SOCK, that a failed lock leaves nothing open, and
 * that release is safe however far start-up got, and that a previous
 * run's hub.state is cleared (step 2). Each test makes its own
 * directory with mkdtemp under /tmp (Windows-mounted drives in WSL2 can't
 * hold sockets). Run under make test / asan / memcheck.
 * Implements SUS-01 through SUS-08.
 *
 * SUS-04 prints "can't lock" to stderr; that output is expected.
 *
 * What these tests cannot prove: "already running" against a second
 * supervisor (an fcntl lock belongs to the whole process, so it takes a
 * second process; test_listen_lock.c LCK-02 forks one), or the signal
 * handlers that write to the pipes (checked by Ctrl-C on the Pi). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "heartbeat.h"
#include "supervisor_startup.h"

/* One test's directory and the sup.sock path inside it. */
typedef struct {
    char dir[32];    /* "/tmp/gt-sus-XXXXXX", the X's filled in by mkdtemp */
    char sock_path[64];
    char lock_path[72];   /* sock_path plus ".lock" */
} startup_fixture;

/* Make a fresh directory and the paths in it. Returns 1 on success. */
static int fixture_open(startup_fixture *fixture)
{
    strcpy(fixture->dir, "/tmp/gt-sus-XXXXXX");
    if (mkdtemp(fixture->dir) == NULL) {
        return 0;
    }
    snprintf(fixture->sock_path, sizeof fixture->sock_path, "%s/sup.sock", fixture->dir);
    snprintf(fixture->lock_path, sizeof fixture->lock_path, "%s.lock", fixture->sock_path);
    return 1;
}

/* Remove whatever a test left in the directory, then the directory. */
static void fixture_close(startup_fixture *fixture)
{
    unlink(fixture->sock_path);
    unlink(fixture->lock_path);
    rmdir(fixture->dir);
}

/* Every descriptor "not open", as start-up expects to begin. */
static void fds_reset(gt_sup_start_up_fds *fds)
{
    fds->lock_fd = -1;
    fds->sup_fd = -1;
    fds->child_exit_pipe[0] = fds->child_exit_pipe[1] = -1;
    fds->stop_pipe[0] = fds->stop_pipe[1] = -1;
}

/* 1 if `fd` is open, non-blocking and close-on-exec. F_GETFL reads the
 * file's status flags (O_NONBLOCK); F_GETFD the descriptor's own
 * (FD_CLOEXEC). Both return -1 for a descriptor that isn't open. */
static int nonblocking_cloexec(int fd)
{
    int status_flags = fcntl(fd, F_GETFL);
    int descriptor_flags = fcntl(fd, F_GETFD);
    return status_flags >= 0 && (status_flags & O_NONBLOCK) != 0
        && descriptor_flags >= 0 && (descriptor_flags & FD_CLOEXEC) != 0;
}

/* ---- SUS-01: every wake pipe end is non-blocking, cloexec ---- */
static void test_sus01_wake_pipe_flags(void)
{
    gt_sup_start_up_fds fds;
    fds_reset(&fds);

    CHECK_EQ(gt_sup_open_wake_pipes(&fds), 1);
    /* Invariant: ends 0..end_index-1 of both pipes have been checked. */
    for (int end_index = 0; end_index < 2; end_index++) {
        CHECK(nonblocking_cloexec(fds.child_exit_pipe[end_index]));
        CHECK(nonblocking_cloexec(fds.stop_pipe[end_index]));
    }
    gt_sup_release_start_up("/tmp/gt-sus-unused.sock", &fds);   /* sup_fd -1: path untouched */
}

/* ---- SUS-02: drain empties a pipe holding many bytes ----
 * 100 bytes is more than one 64-byte read, so drain must loop. Afterwards
 * a read finds nothing and, non-blocking, returns -1 instead of waiting. */
static void test_sus02_drain_empties(void)
{
    gt_sup_start_up_fds fds;
    fds_reset(&fds);
    CHECK_EQ(gt_sup_open_wake_pipes(&fds), 1);

    char wake_bytes[100];
    memset(wake_bytes, 'w', sizeof wake_bytes);
    CHECK_EQ(write(fds.child_exit_pipe[1], wake_bytes, sizeof wake_bytes), 100);

    gt_sup_drain_wake_pipe(fds.child_exit_pipe[0]);
    char leftover;
    CHECK_EQ(read(fds.child_exit_pipe[0], &leftover, 1), -1);
    gt_sup_release_start_up("/tmp/gt-sus-unused.sock", &fds);
}

/* ---- SUS-03: sup.sock replaces a leftover, sets GT_SUP_SOCK ----
 * A plain file at sup.sock stands in for a dead supervisor's leftover.
 * `struct stat` is what stat() fills in about a path; S_ISSOCK asks
 * whether its st_mode says "socket". */
static void test_sus03_sock_replaces_leftover(void)
{
    startup_fixture fixture;
    CHECK(fixture_open(&fixture));
    FILE *leftover = fopen(fixture.sock_path, "w");   /* FILE is C's buffered file handle */
    CHECK(leftover != NULL);
    if (leftover != NULL) {
        fclose(leftover);
    }
    gt_sup_start_up_fds fds;
    fds_reset(&fds);

    CHECK_EQ(gt_sup_take_lock(fixture.sock_path, &fds), 1);
    CHECK_EQ(gt_sup_open_sup_sock(fixture.sock_path, &fds), 1);
    CHECK(fds.sup_fd >= 0);
    CHECK(nonblocking_cloexec(fds.sup_fd));
    struct stat sock_info;
    CHECK(stat(fixture.sock_path, &sock_info) == 0 && S_ISSOCK(sock_info.st_mode));
    const char *env_path = getenv(GT_HB_SOCK_ENV);
    CHECK(env_path != NULL && strcmp(env_path, fixture.sock_path) == 0);

    gt_sup_release_start_up(fixture.sock_path, &fds);
    fixture_close(&fixture);
}

/* ---- SUS-04: a failed lock returns 0 and opens nothing ----
 * The directory doesn't exist, so the lock file can't be created. */
static void test_sus04_lock_fails_cleanly(void)
{
    gt_sup_start_up_fds fds;
    fds_reset(&fds);

    CHECK_EQ(gt_sup_take_lock("/tmp/gt-sus-no-such-dir/sup.sock", &fds), 0);
    CHECK_EQ(fds.lock_fd, -1);
}

/* ---- SUS-05: release with nothing open touches nothing ----
 * A file at sup.sock stands in for another supervisor's socket: with
 * sup_fd still -1 this process never bound it, so it must stay. */
static void test_sus05_release_nothing_open(void)
{
    startup_fixture fixture;
    CHECK(fixture_open(&fixture));
    FILE *other_socket = fopen(fixture.sock_path, "w");
    CHECK(other_socket != NULL);
    if (other_socket != NULL) {
        fclose(other_socket);
    }
    gt_sup_start_up_fds fds;
    fds_reset(&fds);

    gt_sup_release_start_up(fixture.sock_path, &fds);
    CHECK_EQ(access(fixture.sock_path, F_OK), 0);   /* access: 0 if the path exists */
    fixture_close(&fixture);
}

/* ---- SUS-06: release after full start-up closes all ----
 * The descriptor numbers are copied before release; fcntl F_GETFD on a
 * closed one returns -1. Nothing is opened in between, so none of the
 * numbers can have been handed out again. */
static void test_sus06_release_closes_all(void)
{
    startup_fixture fixture;
    CHECK(fixture_open(&fixture));
    gt_sup_start_up_fds fds;
    fds_reset(&fds);
    CHECK_EQ(gt_sup_take_lock(fixture.sock_path, &fds), 1);
    CHECK_EQ(gt_sup_open_sup_sock(fixture.sock_path, &fds), 1);
    CHECK_EQ(gt_sup_open_wake_pipes(&fds), 1);
    const int opened[] = { fds.lock_fd, fds.sup_fd, fds.child_exit_pipe[0],
                           fds.child_exit_pipe[1], fds.stop_pipe[0], fds.stop_pipe[1] };

    gt_sup_release_start_up(fixture.sock_path, &fds);
    /* Invariant: opened[0..fd_index-1] have been checked closed. */
    for (size_t fd_index = 0; fd_index < sizeof opened / sizeof opened[0]; fd_index++) {
        CHECK_EQ(fcntl(opened[fd_index], F_GETFD), -1);
    }
    CHECK(access(fixture.sock_path, F_OK) != 0);
    fixture_close(&fixture);
}

/* ---- SUS-07: a stale hub.state is removed ----
 * A file left by a previous run is deleted (returns 1), so the new run's
 * hub starts fresh. */
static void test_sus07_stale_state_removed(void)
{
    startup_fixture fixture;
    CHECK(fixture_open(&fixture));
    char state_path[64];
    snprintf(state_path, sizeof state_path, "%s/hub.state", fixture.dir);
    FILE *stale = fopen(state_path, "w");
    CHECK(stale != NULL);
    if (stale != NULL) {
        fclose(stale);
    }

    CHECK_EQ(gt_sup_remove_stale_state(state_path), 1);
    CHECK(access(state_path, F_OK) != 0);
    fixture_close(&fixture);
}

/* ---- SUS-08: no file is fine; one that can't go is -1 ----
 * No hub.state (the usual fresh start) returns 0, not an error. A
 * directory in its place can't be unlinked: -1, and it is left alone. */
static void test_sus08_absent_or_unremovable(void)
{
    startup_fixture fixture;
    CHECK(fixture_open(&fixture));
    char state_path[64];
    snprintf(state_path, sizeof state_path, "%s/hub.state", fixture.dir);

    CHECK_EQ(gt_sup_remove_stale_state(state_path), 0);
    CHECK_EQ(mkdir(state_path, 0700), 0);
    CHECK_EQ(gt_sup_remove_stale_state(state_path), -1);
    CHECK_EQ(access(state_path, F_OK), 0);
    rmdir(state_path);
    fixture_close(&fixture);
}

static const test_case_t tests[] = {
    { "SUS-01", "every wake pipe end is non-blocking, cloexec", test_sus01_wake_pipe_flags },
    { "SUS-02", "drain empties a pipe holding many bytes", test_sus02_drain_empties },
    { "SUS-03", "sup.sock replaces leftover, sets GT_SUP_SOCK", test_sus03_sock_replaces_leftover },
    { "SUS-04", "a failed lock returns 0 and opens nothing", test_sus04_lock_fails_cleanly },
    { "SUS-05", "release with nothing open touches nothing", test_sus05_release_nothing_open },
    { "SUS-06", "release after full start-up closes all", test_sus06_release_closes_all },
    { "SUS-07", "a stale hub.state is removed", test_sus07_stale_state_removed },
    { "SUS-08", "no file is fine; one that can't go is -1", test_sus08_absent_or_unremovable },
};

int main(void) { return RUN_TESTS(tests); }
