/* Unit tests for telling systemd how the supervisor is doing
 * (src/supervisor/sd_notify.c): gt_sd_notify_open, gt_sd_notify_send and
 * gt_sd_notify_close.
 *
 * Purpose: prove the supervisor's READY / WATCHDOG / STOPPING messages
 * reach systemd's NOTIFY_SOCKET exactly as systemd expects them (plain
 * text, one datagram each, no '\0'), at a path or at an abstract "@name",
 * that a supervisor started by hand (no NOTIFY_SOCKET) sends nothing, and
 * that nobody listening is an error returned at once, never a wait. A real
 * AF_UNIX SOCK_DGRAM socket (the "receiver") stands in for systemd, in a
 * mkdtemp directory under /tmp, like test_hb_client.c. Run under make test
 * / asan / memcheck. Implements SNF-01 through SNF-05.
 *
 * What these tests cannot prove: that systemd acts on the messages (the
 * service on the Pi, step E10). */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "check.h"
#include "sd_notify.h"

/* systemd's end of NOTIFY_SOCKET, in a private directory (or, for an
 * abstract address, with no file at all). */
typedef struct {
    char dir[32];        /* "/tmp/gt-snf-XXXXXX", filled in by mkdtemp */
    char address[64];    /* what NOTIFY_SOCKET would hold */
    int  fd;             /* -1 until receiver_bind */
} receiver;

/* Make the directory and a path address in it, without binding yet.
 * Returns 1 on success. */
static int receiver_init(receiver *fixture)
{
    strcpy(fixture->dir, "/tmp/gt-snf-XXXXXX");
    fixture->fd = -1;
    if (mkdtemp(fixture->dir) == NULL) {
        return 0;
    }
    snprintf(fixture->address, sizeof fixture->address, "%s/notify", fixture->dir);
    return 1;
}

/* Bind a non-blocking SOCK_DGRAM socket at fixture->address. An address
 * beginning with '@' is abstract: the kernel takes a leading '\0' in
 * sun_path, and the name's length must be given exactly, because an
 * abstract name may itself contain '\0' bytes. Returns 1 on success. */
static int receiver_bind(receiver *fixture)
{
    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    socklen_t address_length = sizeof address;
    if (fixture->address[0] == '@') {
        size_t name_length = strlen(fixture->address);   /* '@' becomes '\0' */
        memcpy(address.sun_path, fixture->address, name_length);
        address.sun_path[0] = '\0';
        address_length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + name_length);
    } else {
        strcpy(address.sun_path, fixture->address);
    }
    fixture->fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (fixture->fd < 0) {
        return 0;
    }
    return bind(fixture->fd, (struct sockaddr *)&address, address_length) == 0;
}

/* Take one waiting datagram into `buffer` (cap bytes), without waiting.
 * Returns its length, or -1 if none is waiting. */
static long receiver_take(receiver *fixture, char *buffer, size_t cap)
{
    return (long)recv(fixture->fd, buffer, cap, MSG_DONTWAIT);
}

/* Close and remove everything the fixture made. */
static void receiver_cleanup(receiver *fixture)
{
    if (fixture->fd >= 0) {
        close(fixture->fd);
        fixture->fd = -1;
    }
    if (fixture->address[0] != '@') {
        unlink(fixture->address);
    }
    rmdir(fixture->dir);
}

/* ---- SNF-01: no NOTIFY_SOCKET means nothing is sent ----
 * Started by hand, NOTIFY_SOCKET is unset (NULL) or empty. open succeeds
 * and leaves the notifier off; send does nothing and reports GT_OK, so the
 * supervisor's loop needn't care whether systemd started it. */
static void test_snf01_off_without_socket(void)
{
    gt_sd_notify unset_notifier;
    gt_sd_notify empty_notifier;

    CHECK_EQ(gt_sd_notify_open(&unset_notifier, NULL), GT_OK);
    CHECK_EQ(unset_notifier.socket_fd, -1);
    CHECK_EQ(gt_sd_notify_send(&unset_notifier, "READY=1"), GT_OK);

    CHECK_EQ(gt_sd_notify_open(&empty_notifier, ""), GT_OK);
    CHECK_EQ(empty_notifier.socket_fd, -1);
    CHECK_EQ(gt_sd_notify_send(&empty_notifier, "WATCHDOG=1"), GT_OK);

    gt_sd_notify_close(&unset_notifier);
    gt_sd_notify_close(&empty_notifier);
}

/* ---- SNF-02: a path socket gets exactly the message ----
 * systemd reads each datagram as "KEY=VALUE" text with no ending '\0':
 * "READY=1" arrives as exactly 7 bytes, then "WATCHDOG=1" as 10. */
static void test_snf02_path_gets_exact_text(void)
{
    receiver fixture;
    gt_sd_notify notifier;
    char buffer[32];
    CHECK(receiver_init(&fixture));
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_sd_notify_open(&notifier, fixture.address), GT_OK);

    CHECK_EQ(gt_sd_notify_send(&notifier, "READY=1"), GT_OK);
    CHECK_EQ(receiver_take(&fixture, buffer, sizeof buffer), 7L);
    CHECK(memcmp(buffer, "READY=1", 7) == 0);
    CHECK_EQ(gt_sd_notify_send(&notifier, "WATCHDOG=1"), GT_OK);
    CHECK_EQ(receiver_take(&fixture, buffer, sizeof buffer), 10L);
    CHECK(memcmp(buffer, "WATCHDOG=1", 10) == 0);

    gt_sd_notify_close(&notifier);
    receiver_cleanup(&fixture);
}

/* ---- SNF-03: an @abstract address works ----
 * systemd often hands out an abstract socket ("@/org/freedesktop/..."): a
 * name with no file. The notifier must send to the '\0'-led name with its
 * exact length, or the message goes nowhere. The name here is made unique
 * per run from the temp directory. */
static void test_snf03_abstract_address(void)
{
    receiver fixture;
    gt_sd_notify notifier;
    char buffer[32];
    CHECK(receiver_init(&fixture));
    snprintf(fixture.address, sizeof fixture.address, "@%s-abstract", fixture.dir);
    CHECK(receiver_bind(&fixture));
    CHECK_EQ(gt_sd_notify_open(&notifier, fixture.address), GT_OK);
    CHECK_EQ(notifier.abstract, 1);

    CHECK_EQ(gt_sd_notify_send(&notifier, "STOPPING=1"), GT_OK);
    CHECK_EQ(receiver_take(&fixture, buffer, sizeof buffer), 10L);
    CHECK(memcmp(buffer, "STOPPING=1", 10) == 0);

    gt_sd_notify_close(&notifier);
    receiver_cleanup(&fixture);
}

/* ---- SNF-04: nobody listening fails at once ----
 * The address names a socket nobody has bound (systemd gone). send
 * returns GT_ERR_IO straight away instead of waiting; the supervisor just
 * carries on, and systemd, if it comes back, gets the next ping. */
static void test_snf04_no_listener_fails_fast(void)
{
    receiver fixture;
    gt_sd_notify notifier;
    CHECK(receiver_init(&fixture));
    CHECK_EQ(gt_sd_notify_open(&notifier, fixture.address), GT_OK);

    CHECK_EQ(gt_sd_notify_send(&notifier, "WATCHDOG=1"), GT_ERR_IO);
    CHECK_EQ(gt_sd_notify_send(&notifier, "WATCHDOG=1"), GT_ERR_IO);

    gt_sd_notify_close(&notifier);
    receiver_cleanup(&fixture);
}

/* ---- SNF-05: bad arguments are rejected safely ----
 * NULL notifier, and an address with no room for its '\0' in sun_path,
 * are GT_ERR_INVAL, leaving the notifier off. A NULL message is
 * GT_ERR_INVAL. close is safe twice and with NULL. */
static void test_snf05_bad_args(void)
{
    gt_sd_notify notifier;
    char too_long[GT_SD_NOTIFY_PATH_MAX + 1];
    memset(too_long, 'a', GT_SD_NOTIFY_PATH_MAX);
    too_long[GT_SD_NOTIFY_PATH_MAX] = '\0';

    CHECK_EQ(gt_sd_notify_open(NULL, "/tmp/notify"), GT_ERR_INVAL);
    CHECK_EQ(gt_sd_notify_open(&notifier, too_long), GT_ERR_INVAL);
    CHECK_EQ(notifier.socket_fd, -1);
    CHECK_EQ(gt_sd_notify_send(&notifier, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_sd_notify_send(NULL, "READY=1"), GT_ERR_INVAL);
    gt_sd_notify_close(&notifier);
    gt_sd_notify_close(&notifier);
    gt_sd_notify_close(NULL);
}

static const test_case_t tests[] = {
    {"SNF-01", "no NOTIFY_SOCKET means nothing is sent", test_snf01_off_without_socket},
    {"SNF-02", "a path socket gets exactly the message", test_snf02_path_gets_exact_text},
    {"SNF-03", "an @abstract address works", test_snf03_abstract_address},
    {"SNF-04", "nobody listening fails at once", test_snf04_no_listener_fails_fast},
    {"SNF-05", "bad arguments are rejected safely", test_snf05_bad_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
