/* Tests for reading one sensor message (src/hub/hub_reader.c):
 * gt_hub_read_message.
 *
 * Purpose: prove one read of one connection does what the Hub rows of
 * DESIGN.md call for: a good frame is judged and its record queued, an
 * empty connection is left alone, a hang-up or a bad frame closes the
 * connection, a rejected reading queues nothing, and a sensor's new
 * connection marks its older one to close. A counter jump queues the
 * hub's GAP before the reading (PF-26). With a state file, the hub's
 * per-sensor state is saved after each message, and a failing save is
 * logged once without costing any data (step 2).
 *
 * The sensor side is a real AF_UNIX SOCK_SEQPACKET socketpair (no
 * listener needed): one end goes in the table, the test writes to the
 * other. The sender runs over tests/fake_sock.h and is never pumped, so a
 * pushed record just stays queued and its stats show it.
 * Implements HRD-01 through HRD-09. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "fake_sock.h"
#include "gt_clock.h"
#include "hub.h"
#include "hub_reader.h"
#include "hub_sender.h"

#define MAX_EVENTS 16

static fake_sock fake;

/* Event names the reader logged, in order. */
typedef struct {
    size_t count;
    char   events[MAX_EVENTS][32];
} event_book;

static event_book book;

/* The fake log callback: copy the event name into the book (log_ctx). */
static void record_log(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    event_book *records = log_ctx;
    (void)level;
    (void)fields;
    if (records->count < MAX_EVENTS) {
        strncpy(records->events[records->count], event, sizeof records->events[0] - 1);
        records->count++;
    }
}

/* How many logged events were called `event`. */
static size_t logged(const char *event)
{
    size_t matches = 0;
    /* Invariant: matches counts book.events[0..log_index-1] equal to event. */
    for (size_t log_index = 0; log_index < book.count; log_index++) {
        if (strcmp(book.events[log_index], event) == 0) {
            matches++;
        }
    }
    return matches;
}

/* One test's hub, sender, log and connection table. */
typedef struct {
    gt_hub_serve_ctx  config;
    gt_hub_conn_table table;
} reader_fixture;

/* A fresh hub, a sender over the fake, an empty book and an empty table. */
static void start(reader_fixture *fixture)
{
    memset(fixture, 0, sizeof *fixture);
    memset(&book, 0, sizeof book);
    fixture->config.sender = gt_hub_sender_open_ops(fake_sock_ops(&fake), &fake);
    fixture->config.hub = gt_hub_create(gt_monotonic_ms());
    fixture->config.log = record_log;
    fixture->config.log_ctx = &book;
    gt_hub_conns_init(&fixture->table);
    CHECK(fixture->config.sender != NULL);
    CHECK(fixture->config.hub != NULL);
}

/* Free everything start made, and close the hub side of every connection. */
static void finish(reader_fixture *fixture)
{
    gt_hub_conns_close_all(&fixture->table);
    gt_hub_sender_close(fixture->config.sender);
    gt_hub_destroy(fixture->config.hub);
}

/* Add a new connection to the table. Returns the sensor's end of the
 * socketpair, which the test writes to and must close. */
static int connect_sensor(reader_fixture *fixture)
{
    int socket_pair[2] = { -1, -1 };
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, socket_pair) == 0);
    CHECK(gt_hub_conns_add(&fixture->table, socket_pair[0]));
    return socket_pair[1];
}

/* Send one 16 B DATA message, as a sensor's client would. */
static void send_reading(int sensor_fd, uint8_t sensor_id, uint32_t counter, uint32_t value)
{
    const gt_msg message = { .type = GT_MSG_DATA, .sensor_id = sensor_id, .counter = counter,
                             .read_ms = 0, .value = value };
    uint8_t frame[GT_MSG_SIZE];
    CHECK_EQ(gt_msg_encode(&message, frame), GT_OK);
    CHECK(send(sensor_fd, frame, sizeof frame, 0) == (ssize_t)sizeof frame);
}

/* How many records the sender holds. */
static uint32_t queued_records(const reader_fixture *fixture)
{
    gt_hub_send_stats stats;
    CHECK_EQ(gt_hub_sender_stats(fixture->config.sender, &stats), GT_OK);
    return stats.queued;
}

/* ---- HRD-01: a good frame is judged and its record queued ---- */
static void test_hrd01_good_frame_queued(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    send_reading(sensor_fd, GT_SENSOR_LIGHT, 0, 120);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    CHECK_EQ(queued_records(&fixture), 1);
    CHECK_EQ(fixture.table.connections[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(logged("sensor_connected"), 1);
    close(sensor_fd);
    finish(&fixture);
}

/* ---- HRD-02: nothing waiting reads as empty ---- */
static void test_hrd02_nothing_waiting(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_EMPTY);
    CHECK_EQ(queued_records(&fixture), 0);
    CHECK_EQ(book.count, 0);
    close(sensor_fd);
    finish(&fixture);
}

/* ---- HRD-03: a hang-up closes, sensor_disconnected ---- */
static void test_hrd03_hangup_closes(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    close(sensor_fd);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_CLOSE);
    CHECK_EQ(logged("sensor_disconnected"), 1);
    finish(&fixture);
}

/* ---- HRD-04: an oversized frame closes, ipc_bad_message ---- */
static void test_hrd04_oversized_frame_closes(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    uint8_t oversized_frame[GT_MSG_SIZE + 1];
    memset(oversized_frame, 0, sizeof oversized_frame);
    CHECK(send(sensor_fd, oversized_frame, sizeof oversized_frame, 0) ==
          (ssize_t)sizeof oversized_frame);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_CLOSE);
    CHECK_EQ(logged("ipc_bad_message"), 1);
    CHECK_EQ(queued_records(&fixture), 0);
    close(sensor_fd);
    finish(&fixture);
}

/* ---- HRD-05: a rejected reading queues nothing ---- */
static void test_hrd05_invalid_reading_not_queued(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    send_reading(sensor_fd, GT_SENSOR_SOIL, 0, 0xFFFFu);   /* above GT_HUB_SOIL_RAW_MAX */
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    CHECK_EQ(queued_records(&fixture), 0);
    CHECK_EQ(logged("reading_invalid"), 1);
    close(sensor_fd);
    finish(&fixture);
}

/* ---- HRD-06: a new connection marks the sensor's older one ---- */
static void test_hrd06_new_client_marks_older(void)
{
    reader_fixture fixture;
    start(&fixture);
    int older_sensor_fd = connect_sensor(&fixture);
    int newer_sensor_fd = connect_sensor(&fixture);
    send_reading(older_sensor_fd, GT_SENSOR_LIGHT, 0, 100);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    send_reading(newer_sensor_fd, GT_SENSOR_LIGHT, 1, 110);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 1), GT_HUB_READ_GOT_MESSAGE);
    CHECK(fixture.table.connections[0].marked_for_close);
    CHECK(!fixture.table.connections[1].marked_for_close);
    CHECK_EQ(logged("sensor_duplicate_client"), 1);
    close(older_sensor_fd);
    close(newer_sensor_fd);
    finish(&fixture);
}

/* ---- HRD-07: a jump queues the GAP and the reading ----
 * Light sends 0, then 3: counters 1 and 2 never arrived. The reader logs
 * sensor_seq_gap once and queues three records: DATA 0, then the hub's
 * jump GAP, then DATA 3 (PF-26). */
static void test_hrd07_jump_queues_gap_and_reading(void)
{
    reader_fixture fixture;
    start(&fixture);
    int sensor_fd = connect_sensor(&fixture);
    send_reading(sensor_fd, GT_SENSOR_LIGHT, 0, 100);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    send_reading(sensor_fd, GT_SENSOR_LIGHT, 3, 130);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    CHECK_EQ(queued_records(&fixture), 3);
    CHECK_EQ(logged("sensor_seq_gap"), 1);
    close(sensor_fd);
    finish(&fixture);
}

/* ---- HRD-08: the state is saved after each message ----
 * With a state file in a fresh directory, light's DATA 0 and DATA 1 are
 * read: the file then says light is known and expects 2 next, which is
 * what a restarted hub would load (step 2). Soil sent nothing. HRD-01..07
 * run with no state file, so nothing is saved there. */
static void test_hrd08_state_saved_after_message(void)
{
    char dir[32] = "/tmp/gt-hrd-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[64];
    snprintf(path, sizeof path, "%s/hub.state", dir);
    gt_hub_state_file state_file = { .path = path, .write_failing = 0 };
    reader_fixture fixture;
    start(&fixture);
    fixture.config.state_file = &state_file;
    int sensor_fd = connect_sensor(&fixture);

    send_reading(sensor_fd, GT_SENSOR_LIGHT, 0, 100);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    send_reading(sensor_fd, GT_SENSOR_LIGHT, 1, 110);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    gt_hub_state saved;
    CHECK_EQ(gt_hub_state_read(path, &saved), GT_OK);
    CHECK_EQ(saved.sensors[GT_SENSOR_LIGHT].known, 1);
    CHECK(saved.sensors[GT_SENSOR_LIGHT].expected_counter == 2);
    CHECK_EQ(saved.sensors[GT_SENSOR_SOIL].known, 0);
    CHECK_EQ(logged("hub_state_write_error"), 0);

    close(sensor_fd);
    finish(&fixture);
    unlink(path);
    rmdir(dir);
}

/* ---- HRD-09: a failing save is logged once, data flows ----
 * The state file's directory doesn't exist, so every save fails. The
 * readings are still queued (saving never costs data), and
 * hub_state_write_error is logged once for the whole failing spell, not
 * once per message. */
static void test_hrd09_failed_save_logged_once(void)
{
    gt_hub_state_file state_file = { .path = "/tmp/gt-hrd-no-such-dir/hub.state",
                                     .write_failing = 0 };
    reader_fixture fixture;
    start(&fixture);
    fixture.config.state_file = &state_file;
    int sensor_fd = connect_sensor(&fixture);

    send_reading(sensor_fd, GT_SENSOR_LIGHT, 0, 100);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    send_reading(sensor_fd, GT_SENSOR_LIGHT, 1, 110);
    CHECK_EQ(gt_hub_read_message(&fixture.config, &fixture.table, 0), GT_HUB_READ_GOT_MESSAGE);
    CHECK_EQ(queued_records(&fixture), 2);
    CHECK_EQ(logged("hub_state_write_error"), 1);
    CHECK_EQ(state_file.write_failing, 1);

    close(sensor_fd);
    finish(&fixture);
}

static const test_case_t tests[] = {
    { "HRD-01", "a good frame is judged and queued",         test_hrd01_good_frame_queued },
    { "HRD-02", "nothing waiting reads as empty",            test_hrd02_nothing_waiting },
    { "HRD-03", "a hang-up closes, sensor_disconnected",     test_hrd03_hangup_closes },
    { "HRD-04", "an oversized frame closes, ipc_bad_message", test_hrd04_oversized_frame_closes },
    { "HRD-05", "a rejected reading queues nothing",         test_hrd05_invalid_reading_not_queued },
    { "HRD-06", "a new connection marks the older one",      test_hrd06_new_client_marks_older },
    { "HRD-07", "a jump queues the GAP and the reading",     test_hrd07_jump_queues_gap_and_reading },
    { "HRD-08", "the state is saved after each message",     test_hrd08_state_saved_after_message },
    { "HRD-09", "a failing save is logged once, data flows", test_hrd09_failed_save_logged_once },
};

int main(void)
{
    return RUN_TESTS(tests);
}
