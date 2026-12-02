/* Unit tests for the heartbeat client (src/common/heartbeat_client.c):
 * gt_hb_client_open, gt_hb_client_tick and gt_hb_client_close.
 *
 * Purpose: prove a child's beats reach sup.sock once a second with the
 * right contents, that a client with no GT_SUP_SOCK does nothing, and that
 * a missing, returning or hung supervisor is reported once per spell and
 * never blocks the child. Uses a real AF_UNIX SOCK_DGRAM socket (the
 * "receiver", standing in for the supervisor) in its own mkdtemp directory
 * under /tmp, like test_ipc_loopback.c: Windows-mounted drives in WSL2
 * don't reliably support socket files. Time is passed in, so nothing
 * sleeps; every recv uses MSG_DONTWAIT, so a missing beat is a FAIL, not a
 * hang. Run under make test / asan / memcheck. Implements HBC-01 through
 * HBC-08.
 *
 * What these tests cannot prove: that each process calls tick from its
 * loop often enough (step E7), or the supervisor's side (step E8). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "check.h"
#include "heartbeat.h"

/* Arbitrary start time (not 0, so "due at once" doesn't depend on it). */
#define START_MS 70000u

/* The supervisor's end of sup.sock, in a private directory. */
typedef struct {
    char dir[32];    /* "/tmp/gt-hbc-XXXXXX", the X's filled in by mkdtemp */
    char path[64];   /* dir + "/sup.sock" */
    int  fd;         /* -1 until receiver_bind */
} receiver;

/* Make the directory and the path, but don't bind yet (so a test can
 * start with no supervisor). Returns 1 on success. */
static int receiver_init(receiver *fixture)
{
    strcpy(fixture->dir, "/tmp/gt-hbc-XXXXXX");
    fixture->fd = -1;
    if (mkdtemp(fixture->dir) == NULL) {
        return 0;
    }
    snprintf(fixture->path, sizeof fixture->path, "%s/sup.sock", fixture->dir);
    return 1;
}

/* Bind a non-blocking SOCK_DGRAM socket at fixture->path, as the
 * supervisor will. `struct sockaddr_un` is the address type for AF_UNIX
 * sockets: a family field plus the path. bind() takes the generic
 * `struct sockaddr *`, hence the cast. Returns 1 on success. */
static int receiver_bind(receiver *fixture)
{
    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, fixture->path);

    fixture->fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (fixture->fd < 0) {
        return 0;
    }
    return bind(fixture->fd, (struct sockaddr *)&address, sizeof address) == 0;
}

/* Take one waiting datagram, without waiting. Reads into one byte more
 * than a beat, so an oversized datagram shows up as 17. Returns its
 * length, or -1 if none is waiting. */
static long receiver_take(receiver *fixture, uint8_t buffer[GT_HB_SIZE + 1])
{
    return (long)recv(fixture->fd, buffer, GT_HB_SIZE + 1, MSG_DONTWAIT);
}

/* Close and remove everything receiver_init / receiver_bind made. */
static void receiver_cleanup(receiver *fixture)
{
    if (fixture->fd >= 0) {
        close(fixture->fd);
        fixture->fd = -1;
    }
    unlink(fixture->path);
    rmdir(fixture->dir);
}

/* ---- HBC-01: no GT_SUP_SOCK means no beats ----
 * A process started by hand has no GT_SUP_SOCK, so the path is NULL (or
 * empty). open succeeds and leaves the client disabled; tick sends
 * nothing and reports nothing, however much time passes. */
static void test_hbc01_disabled_without_path(void)
{
    gt_hb_client null_path_client;
    gt_hb_client empty_path_client;

    CHECK_EQ(gt_hb_client_open(&null_path_client, GT_CHILD_LIGHT, NULL), GT_OK);
    CHECK_EQ(null_path_client.socket_fd, -1);
    CHECK_EQ(gt_hb_client_tick(&null_path_client, START_MS, 1, 0), 0u);
    CHECK_EQ(gt_hb_client_tick(&null_path_client, START_MS + 5000u, 2, 0), 0u);

    CHECK_EQ(gt_hb_client_open(&empty_path_client, GT_CHILD_LIGHT, ""), GT_OK);
    CHECK_EQ(empty_path_client.socket_fd, -1);
    CHECK_EQ(gt_hb_client_tick(&empty_path_client, START_MS, 1, 0), 0u);

    gt_hb_client_close(&null_path_client);
    gt_hb_client_close(&empty_path_client);
}

/* ---- HBC-02: the first tick sends a beat at once ----
 * With the supervisor listening, the very first tick sends a beat (a new
 * child must beat inside its 5 s grace). The receiver gets exactly 16
 * bytes, which decode to this child_id, this process's pid, and the
 * progress and stall_ms the tick was given. */
static void test_hbc02_first_tick_beats(void)
{
    receiver fixture;
    gt_hb_client client;
    uint8_t buffer[GT_HB_SIZE + 1];
    gt_hb beat;
    CHECK(receiver_init(&fixture));
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_STORAGE, fixture.path), GT_OK);

    CHECK_EQ(gt_hb_client_tick(&client, START_MS, 4242u, 17u), 0u);
    CHECK_EQ(receiver_take(&fixture, buffer), (long)GT_HB_SIZE);
    CHECK_EQ(gt_hb_decode(buffer, &beat), GT_OK);
    CHECK_EQ(beat.child_id, GT_CHILD_STORAGE);
    CHECK_EQ(beat.pid, (uint32_t)getpid());
    CHECK_EQ(beat.progress, 4242u);
    CHECK_EQ(beat.stall_ms, 17u);
    CHECK_EQ(receiver_take(&fixture, buffer), -1L);

    gt_hb_client_close(&client);
    receiver_cleanup(&fixture);
}

/* ---- HBC-03: one beat a second, no more ----
 * A child's loop may call tick far more often than once a second (the
 * hub's poll loop does). After the first beat, ticks up to +999 send
 * nothing; the tick at +1000 sends the second beat, carrying the new
 * progress. */
static void test_hbc03_one_beat_per_second(void)
{
    receiver fixture;
    gt_hb_client client;
    uint8_t buffer[GT_HB_SIZE + 1];
    gt_hb beat;
    CHECK(receiver_init(&fixture));
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_HUB, fixture.path), GT_OK);

    gt_hb_client_tick(&client, START_MS, 1u, 0u);
    CHECK_EQ(receiver_take(&fixture, buffer), (long)GT_HB_SIZE);

    gt_hb_client_tick(&client, START_MS + 500u, 2u, 0u);
    gt_hb_client_tick(&client, START_MS + 999u, 3u, 0u);
    CHECK_EQ(receiver_take(&fixture, buffer), -1L);

    gt_hb_client_tick(&client, START_MS + GT_HB_PERIOD_MS, 4u, 0u);
    CHECK_EQ(receiver_take(&fixture, buffer), (long)GT_HB_SIZE);
    CHECK_EQ(gt_hb_decode(buffer, &beat), GT_OK);
    CHECK_EQ(beat.progress, 4u);

    gt_hb_client_close(&client);
    receiver_cleanup(&fixture);
}

/* ---- HBC-04: no supervisor is reported once per spell ----
 * sup.sock doesn't exist yet (the supervisor is restarting). The first
 * due tick fails and reports SEND_ERROR with the reason in last_errno
 * (ENOENT: no such file). The next due ticks fail too but report
 * nothing, so a long absence costs one log line, not one a second. */
static void test_hbc04_missing_supervisor_once(void)
{
    receiver fixture;
    gt_hb_client client;
    CHECK(receiver_init(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_SOIL, fixture.path), GT_OK);

    CHECK_EQ(gt_hb_client_tick(&client, START_MS, 1u, 0u), GT_HB_EV_SEND_ERROR);
    CHECK_EQ(client.last_errno, ENOENT);
    CHECK_EQ(gt_hb_client_tick(&client, START_MS + 1000u, 2u, 0u), 0u);
    CHECK_EQ(gt_hb_client_tick(&client, START_MS + 2000u, 3u, 0u), 0u);
    CHECK_EQ(client.in_failed_spell, 1);

    gt_hb_client_close(&client);
    receiver_cleanup(&fixture);
}

/* ---- HBC-05: a returning supervisor is reported once ----
 * The first beat fails (no sup.sock). Then the supervisor binds it. The
 * next due tick reaches it, reports RECONNECT, and the receiver gets the
 * beat; the tick after that is back to reporting nothing. There was no
 * connection to remake: each beat is its own datagram. */
static void test_hbc05_returning_supervisor(void)
{
    receiver fixture;
    gt_hb_client client;
    uint8_t buffer[GT_HB_SIZE + 1];
    CHECK(receiver_init(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_LIGHT, fixture.path), GT_OK);

    CHECK_EQ(gt_hb_client_tick(&client, START_MS, 1u, 0u), GT_HB_EV_SEND_ERROR);

    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_hb_client_tick(&client, START_MS + 1000u, 2u, 0u), GT_HB_EV_RECONNECT);
    CHECK_EQ(receiver_take(&fixture, buffer), (long)GT_HB_SIZE);
    CHECK_EQ(client.in_failed_spell, 0);
    CHECK_EQ(gt_hb_client_tick(&client, START_MS + 2000u, 3u, 0u), 0u);

    gt_hb_client_close(&client);
    receiver_cleanup(&fixture);
}

/* ---- HBC-06: a hung supervisor never blocks the child ----
 * The supervisor is bound but never reads (stopped with SIGSTOP, or
 * stuck). 1000 due ticks keep sending into its receive queue until the
 * kernel's limit is reached; from then on each send fails with EAGAIN
 * instead of waiting. Exactly one SEND_ERROR is reported for the whole
 * spell. If tick ever blocked, this test would hang instead of finishing,
 * which is why every send must be non-blocking. */
static void test_hbc06_hung_supervisor_never_blocks(void)
{
    receiver fixture;
    gt_hb_client client;
    uint8_t buffer[GT_HB_SIZE + 1];
    int send_error_reports = 0;
    CHECK(receiver_init(&fixture));
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_HUB, fixture.path), GT_OK);

    /* Invariant: send_error_reports counts the SEND_ERRORs of the ticks
     * before tick_number. */
    for (uint64_t tick_number = 0; tick_number < 1000u; tick_number++) {
        unsigned events = gt_hb_client_tick(&client, START_MS + tick_number * GT_HB_PERIOD_MS,
                                            (uint32_t)tick_number, 0u);
        if (events & GT_HB_EV_SEND_ERROR) {
            send_error_reports++;
        }
    }

    CHECK_EQ(send_error_reports, 1);
    CHECK_EQ(client.last_errno, EAGAIN);
    CHECK_EQ(receiver_take(&fixture, buffer), (long)GT_HB_SIZE);   /* the queue did fill */

    gt_hb_client_close(&client);
    receiver_cleanup(&fixture);
}

/* ---- HBC-07: open rejects bad arguments ----
 * A NULL client, child_id 0 or 5, and a path with no room for its ending
 * '\0' in a socket address are GT_ERR_INVAL. A failed open still leaves
 * the client disabled, so a following tick or close is harmless. */
static void test_hbc07_open_rejects_bad_args(void)
{
    gt_hb_client client;
    char too_long_path[GT_HB_SOCK_PATH_MAX + 1];
    memset(too_long_path, 'a', GT_HB_SOCK_PATH_MAX);
    too_long_path[GT_HB_SOCK_PATH_MAX] = '\0';   /* 108 characters + '\0' */

    CHECK_EQ(gt_hb_client_open(NULL, GT_CHILD_HUB, "/tmp/sup.sock"), GT_ERR_INVAL);
    CHECK_EQ(gt_hb_client_open(&client, (gt_child_id)0, "/tmp/sup.sock"), GT_ERR_INVAL);
    CHECK_EQ(client.socket_fd, -1);
    CHECK_EQ(gt_hb_client_open(&client, (gt_child_id)(GT_CHILD_COUNT + 1), "/tmp/sup.sock"),
             GT_ERR_INVAL);
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_HUB, too_long_path), GT_ERR_INVAL);
    CHECK_EQ(client.socket_fd, -1);
    CHECK_EQ(gt_hb_client_tick(&client, START_MS, 1u, 0u), 0u);
    gt_hb_client_close(&client);
}

/* ---- HBC-08: close is safe twice; then nothing is sent ----
 * After close the client is disabled: a second close does nothing (it
 * must not close some other descriptor that reused the number), and a
 * tick sends nothing. NULL client is safe for tick and close. */
static void test_hbc08_close_twice_then_silent(void)
{
    receiver fixture;
    gt_hb_client client;
    uint8_t buffer[GT_HB_SIZE + 1];
    CHECK(receiver_init(&fixture));
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_hb_client_open(&client, GT_CHILD_LIGHT, fixture.path), GT_OK);

    gt_hb_client_close(&client);
    CHECK_EQ(client.socket_fd, -1);
    gt_hb_client_close(&client);
    CHECK_EQ(gt_hb_client_tick(&client, START_MS, 1u, 0u), 0u);
    CHECK_EQ(receiver_take(&fixture, buffer), -1L);

    CHECK_EQ(gt_hb_client_tick(NULL, START_MS, 1u, 0u), 0u);
    gt_hb_client_close(NULL);
    receiver_cleanup(&fixture);
}

static const test_case_t tests[] = {
    {"HBC-01", "no GT_SUP_SOCK means no beats", test_hbc01_disabled_without_path},
    {"HBC-02", "the first tick sends a beat at once", test_hbc02_first_tick_beats},
    {"HBC-03", "one beat a second, no more", test_hbc03_one_beat_per_second},
    {"HBC-04", "no supervisor is reported once per spell", test_hbc04_missing_supervisor_once},
    {"HBC-05", "a returning supervisor is reported once", test_hbc05_returning_supervisor},
    {"HBC-06", "a hung supervisor never blocks the child",
     test_hbc06_hung_supervisor_never_blocks},
    {"HBC-07", "open rejects bad arguments", test_hbc07_open_rejects_bad_args},
    {"HBC-08", "close is safe twice; then nothing is sent", test_hbc08_close_twice_then_silent},
};

int main(void)
{
    return RUN_TESTS(tests);
}
