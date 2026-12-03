/* Unit tests for what the supervisor tells systemd
 * (src/supervisor/supervisor_notify.c): gt_sup_tell_systemd.
 *
 * Purpose: prove READY=1 waits until every registered child has started
 * and goes out once, STOPPING=1 goes out once when shutdown begins, and
 * WATCHDOG=1 goes out at most every GT_SUP_WATCHDOG_PING_MS. A real
 * AF_UNIX SOCK_DGRAM socket (the "receiver") stands in for systemd, in a
 * mkdtemp directory under /tmp, like test_sd_notify.c; the supervisor runs
 * on tests/fake_proc.h, so no real children start and time is passed in.
 * Run under make test / asan / memcheck. Implements SNO-01 through SNO-04.
 *
 * What these tests cannot prove: that systemd acts on the messages (the
 * service on the Pi, step E10). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "check.h"
#include "fake_proc.h"
#include "heartbeat.h"
#include "supervisor.h"
#include "supervisor_notify.h"

/* Each child's command line. The fake never runs them. */
static char *const STORAGE_ARGV[] = { "storage_main", "/var/lib/plantpi", "/run/plantpi/storage.sock", NULL };
static char *const HUB_ARGV[]     = { "hub_main", "/run/plantpi/hub.sock", "/run/plantpi/storage.sock", NULL };

/* Arbitrary supervisor start time (not 0, so a forgotten time shows). */
#define START_MS 50000u

/* Room for every event one step can produce in these tests. */
#define EVENT_CAPACITY 16u

/* systemd's end (the receiver), and the supervisor and link under test. */
typedef struct {
    char                dir[32];       /* "/tmp/gt-sno-XXXXXX", filled in by mkdtemp */
    char                address[64];   /* what NOTIFY_SOCKET would hold */
    int                 receiver_fd;   /* -1 until bound */
    gt_supervisor       supervisor;
    fake_proc           fake;
    gt_sup_systemd_link link;
} notify_fixture;

/* Bind the receiver in a fresh directory, open the link to it, and set up
 * a supervisor with storage and hub registered (light and soil left out,
 * as with -x). `struct sockaddr_un` is a Unix-socket address: a family
 * field plus the path. Returns 1 on success. */
static int fixture_open(notify_fixture *fixture)
{
    fixture->receiver_fd = -1;
    strcpy(fixture->dir, "/tmp/gt-sno-XXXXXX");
    if (mkdtemp(fixture->dir) == NULL) {
        return 0;
    }
    snprintf(fixture->address, sizeof fixture->address, "%s/notify", fixture->dir);
    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, fixture->address);
    fixture->receiver_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (fixture->receiver_fd < 0
        || bind(fixture->receiver_fd, (struct sockaddr *)&address, sizeof address) != 0) {
        return 0;
    }

    memset(&fixture->link, 0, sizeof fixture->link);
    if (gt_sd_notify_open(&fixture->link.notifier, fixture->address) != GT_OK) {
        return 0;
    }
    gt_sup_init(&fixture->supervisor, fake_proc_ops(&fixture->fake), &fixture->fake);
    return gt_sup_add_child(&fixture->supervisor, GT_CHILD_STORAGE, STORAGE_ARGV) == GT_OK
        && gt_sup_add_child(&fixture->supervisor, GT_CHILD_HUB, HUB_ARGV) == GT_OK;
}

/* Close and remove everything the fixture made. */
static void fixture_close(notify_fixture *fixture)
{
    gt_sd_notify_close(&fixture->link.notifier);
    if (fixture->receiver_fd >= 0) {
        close(fixture->receiver_fd);
    }
    unlink(fixture->address);
    rmdir(fixture->dir);
}

/* Read every message waiting at the receiver, and return how many were
 * exactly `text`. Messages arrive without a '\0', so each is compared by
 * length first. */
static int count_messages(notify_fixture *fixture, const char *text)
{
    char message[32];
    long length;
    int matches = 0;
    /* Invariant: matches counts the messages read so far equal to text. */
    while ((length = (long)recv(fixture->receiver_fd, message, sizeof message, MSG_DONTWAIT)) >= 0) {
        if ((size_t)length == strlen(text) && memcmp(message, text, (size_t)length) == 0) {
            matches++;
        }
    }
    return matches;
}

/* One supervisor step at now_ms (starting whichever child is due). */
static void step_at(notify_fixture *fixture, uint64_t now_ms)
{
    gt_sup_event events[EVENT_CAPACITY];
    (void)gt_sup_step(&fixture->supervisor, now_ms, events, EVENT_CAPACITY);
}

/* ---- SNO-01: no READY until every child has started ----
 * The first step starts only storage (hub waits for storage's first
 * beat), so no READY. After storage beats, the next step starts hub, and
 * READY goes out. Light and soil aren't registered, so they don't count. */
static void test_sno01_ready_waits_for_all(void)
{
    notify_fixture fixture;
    CHECK(fixture_open(&fixture));

    step_at(&fixture, START_MS);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS);
    CHECK_EQ(count_messages(&fixture, "READY=1"), 0);

    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_STORAGE,
                   .pid = fixture.supervisor.children[GT_CHILD_STORAGE].watch.pid,
                   .progress = 1, .stall_ms = 0 };
    CHECK_EQ(gt_sup_beat(&fixture.supervisor, &beat, START_MS + 10u), 1);
    step_at(&fixture, START_MS + 10u);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 10u);
    CHECK_EQ(count_messages(&fixture, "READY=1"), 1);

    fixture_close(&fixture);
}

/* Start storage, beat from it, then start hub: by START_MS + 10 every
 * registered child has started (the path SNO-01 walks one call at a time). */
static void start_both_children(notify_fixture *fixture)
{
    step_at(fixture, START_MS);
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_STORAGE,
                   .pid = fixture->supervisor.children[GT_CHILD_STORAGE].watch.pid,
                   .progress = 1, .stall_ms = 0 };
    CHECK_EQ(gt_sup_beat(&fixture->supervisor, &beat, START_MS + 10u), 1);
    step_at(fixture, START_MS + 10u);
}

/* ---- SNO-02: READY is sent only once ---- */
static void test_sno02_ready_once(void)
{
    notify_fixture fixture;
    CHECK(fixture_open(&fixture));
    start_both_children(&fixture);

    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 10u);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 20u);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 5000u);
    CHECK_EQ(count_messages(&fixture, "READY=1"), 1);

    fixture_close(&fixture);
}

/* ---- SNO-03: STOPPING is sent once, after shutdown begins ---- */
static void test_sno03_stopping_once(void)
{
    notify_fixture fixture;
    CHECK(fixture_open(&fixture));
    start_both_children(&fixture);

    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 10u);
    CHECK_EQ(count_messages(&fixture, "STOPPING=1"), 0);

    gt_sup_begin_shutdown(&fixture.supervisor);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 20u);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + 30u);
    CHECK_EQ(count_messages(&fixture, "STOPPING=1"), 1);

    fixture_close(&fixture);
}

/* ---- SNO-04: WATCHDOG at most once per ping interval ----
 * The first call pings at once (last_ping_ms starts at 0). One ms short
 * of the interval sends nothing; the full interval sends the next. */
static void test_sno04_watchdog_interval(void)
{
    notify_fixture fixture;
    CHECK(fixture_open(&fixture));

    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS);
    CHECK_EQ(count_messages(&fixture, "WATCHDOG=1"), 1);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + GT_SUP_WATCHDOG_PING_MS - 1u);
    CHECK_EQ(count_messages(&fixture, "WATCHDOG=1"), 0);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + GT_SUP_WATCHDOG_PING_MS);
    CHECK_EQ(count_messages(&fixture, "WATCHDOG=1"), 1);
    gt_sup_tell_systemd(&fixture.link, &fixture.supervisor, START_MS + GT_SUP_WATCHDOG_PING_MS + 500u);
    CHECK_EQ(count_messages(&fixture, "WATCHDOG=1"), 0);

    fixture_close(&fixture);
}

static const test_case_t tests[] = {
    { "SNO-01", "no READY until every child has started", test_sno01_ready_waits_for_all },
    { "SNO-02", "READY is sent only once", test_sno02_ready_once },
    { "SNO-03", "STOPPING is sent once, after shutdown begins", test_sno03_stopping_once },
    { "SNO-04", "WATCHDOG at most once per ping interval", test_sno04_watchdog_interval },
};

int main(void) { return RUN_TESTS(tests); }
