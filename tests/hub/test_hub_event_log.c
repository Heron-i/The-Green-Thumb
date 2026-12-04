/* Unit tests for the hub's event-to-log-line module (src/hub/hub_event_log.c).
 *
 * Purpose: prove each hub, sender, timeout and frame event becomes the log
 * line DESIGN.md's Hub rows call for: the right name, level and key=value
 * facts, one line per set bit, lowest bit first. No sockets and no clock:
 * the log callback is a fake that writes every line into a book, which
 * the test then reads back. gt_hub_log_sender_report reads a real sender's
 * stats, so HEL-12 and HEL-13 open one over tests/fake_sock.h; it is never
 * pumped, so pushed records stay queued.
 * Implements HEL-01 through HEL-15. */
#include <stdbool.h>
#include <string.h>

#include "check.h"
#include "fake_sock.h"
#include "hub_event_log.h"

#define MAX_LINES 8

/* One line the module logged. fields_was_null records a NULL fields
 * argument (an event with no facts), which strcmp could not compare. */
typedef struct {
    gt_log_level level;
    char         event[32];
    char         fields[128];
    bool         fields_was_null;
} logged_line;

/* Every line logged since the book was last cleared, in order. */
typedef struct {
    size_t      count;
    logged_line lines[MAX_LINES];
} line_book;

static line_book book;
static fake_sock fake;

/* The fake log callback: copy one line into the book (log_ctx). */
static void record_line(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    line_book *records = log_ctx;
    if (records->count >= MAX_LINES) {
        return;
    }
    logged_line *line = &records->lines[records->count++];
    line->level = level;
    strncpy(line->event, event, sizeof line->event - 1);
    line->fields_was_null = (fields == NULL);
    if (fields != NULL) {
        strncpy(line->fields, fields, sizeof line->fields - 1);
    }
}

/* A fresh book and a config whose log writes into it. Only log and
 * log_ctx are set: the module must not need the hub or the sender. */
static gt_hub_serve_ctx fresh_config(void)
{
    memset(&book, 0, sizeof book);
    gt_hub_serve_ctx config = { .log = record_line, .log_ctx = &book };
    return config;
}

/* Check book.lines[line_index] has this level, event name and fields. */
static void check_line(size_t line_index, gt_log_level level, const char *event,
                       const char *fields)
{
    const logged_line *line = &book.lines[line_index];
    CHECK_EQ(line->level, level);
    CHECK(strcmp(line->event, event) == 0);
    CHECK(!line->fields_was_null);
    CHECK(strcmp(line->fields, fields) == 0);
}

/* A DATA message from sensor_id with this counter and value. */
static gt_msg data_message(uint8_t sensor_id, uint32_t counter, uint32_t value)
{
    gt_msg message = { .type = GT_MSG_DATA, .sensor_id = sensor_id, .counter = counter,
                       .read_ms = 0, .value = value };
    return message;
}

/* ---- HEL-01: sensor ids map to their log names ---- */
static void test_hel01_sensor_names(void)
{
    CHECK(strcmp(gt_hub_sensor_name(GT_SENSOR_LIGHT), "light") == 0);
    CHECK(strcmp(gt_hub_sensor_name(GT_SENSOR_SOIL), "soil") == 0);
    CHECK(strcmp(gt_hub_sensor_name(GT_SENSOR_ALL), "unknown") == 0);
    CHECK(strcmp(gt_hub_sensor_name(99), "unknown") == 0);
}

/* ---- HEL-02: a seq gap logs expected and got ---- */
static void test_hel02_seq_gap_fields(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_LIGHT, 9, 120);
    gt_hub_result result = { .events = GT_HUB_EV_SEQ_GAP, .expected_counter = 5 };
    gt_hub_log_hub_events(&config, &result, &message);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_WARN, "sensor_seq_gap", "sensor=light expected=5 got=9");
}

/* ---- HEL-03: a duplicate logs expected and got ---- */
static void test_hel03_duplicate_fields(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_SOIL, 3, 400);
    gt_hub_result result = { .events = GT_HUB_EV_DUPLICATE, .expected_counter = 4 };
    gt_hub_log_hub_events(&config, &result, &message);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_WARN, "ipc_duplicate", "sensor=soil expected=4 got=3");
}

/* ---- HEL-04: an invalid reading logs counter and value ---- */
static void test_hel04_invalid_reading_fields(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_SOIL, 3, 0xFFFFu);
    gt_hub_result result = { .events = GT_HUB_EV_READING_INVALID };
    gt_hub_log_hub_events(&config, &result, &message);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_WARN, "reading_invalid", "sensor=soil counter=3 value=65535");
}

/* ---- HEL-05: new client + restart: two lines, lowest bit first ---- */
static void test_hel05_restart_two_lines(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_LIGHT, 0, 50);
    gt_hub_result result = { .events = GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SENSOR_RESTART,
                             .last_seen_us = 100 };
    result.record.timestamp_us = 200;
    gt_hub_log_hub_events(&config, &result, &message);
    CHECK_EQ(book.count, 2);
    check_line(0, GT_LOG_INFO, "sensor_connected", "sensor=light");
    check_line(1, GT_LOG_WARN, "sensor_restart", "sensor=light last_seen_us=100 first_us=200");
}

/* ---- HEL-06: no events or unknown bits log nothing ---- */
static void test_hel06_no_or_unknown_events(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_LIGHT, 1, 10);
    gt_hub_result no_events = { .events = 0 };
    gt_hub_log_hub_events(&config, &no_events, &message);
    gt_hub_result unknown_bit = { .events = 0x100u };
    gt_hub_log_hub_events(&config, &unknown_bit, &message);
    CHECK_EQ(book.count, 0);
}

/* ---- HEL-07: sender events log their stats, lowest bit first ---- */
static void test_hel07_sender_event_fields(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_hub_send_stats stats;
    memset(&stats, 0, sizeof stats);
    stats.resume_seq = 42;
    stats.refused = 7;
    unsigned events = GT_HUB_SENDER_EV_UNREACHABLE | GT_HUB_SENDER_EV_RESUMED |
                      GT_HUB_SENDER_EV_BAD_REPLY | GT_HUB_SENDER_EV_QUEUE_FULL;
    gt_hub_log_sender_events(&config, events, &stats);
    CHECK_EQ(book.count, 4);
    CHECK_EQ(book.lines[0].level, GT_LOG_WARN);
    CHECK(strcmp(book.lines[0].event, "storage_unreachable") == 0);
    CHECK(book.lines[0].fields_was_null);
    check_line(1, GT_LOG_INFO, "seq_resume", "next_seq=42");
    check_line(2, GT_LOG_WARN, "ipc_bad_message", "peer=storage");
    check_line(3, GT_LOG_ERROR, "hub_queue_full", "refused=7");
}

/* ---- HEL-08: each timed-out sensor gets one line ---- */
static void test_hel08_timeouts_per_sensor(void)
{
    gt_hub_serve_ctx config = fresh_config();
    unsigned both_quiet = (1u << GT_SENSOR_LIGHT) | (1u << GT_SENSOR_SOIL);
    gt_hub_log_timeouts(&config, both_quiet);
    CHECK_EQ(book.count, 2);
    check_line(0, GT_LOG_WARN, "sensor_timeout", "sensor=light");
    check_line(1, GT_LOG_WARN, "sensor_timeout", "sensor=soil");
}

/* ---- HEL-09: an empty timeout mask logs nothing ---- */
static void test_hel09_no_timeouts(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_hub_log_timeouts(&config, 0);
    CHECK_EQ(book.count, 0);
}

/* ---- HEL-10: a malformed frame is ipc_bad_message ---- */
static void test_hel10_bad_frame_is_warn(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_hub_log_frame_error(&config, GT_SENSOR_SOIL, GT_ERR_CORRUPT, 17);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_WARN, "ipc_bad_message", "sensor=soil len=17");
}

/* ---- HEL-11: a hang-up is sensor_disconnected at INFO ---- */
static void test_hel11_hangup_is_info(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_hub_log_frame_error(&config, GT_SENSOR_LIGHT, GT_ERR_IO, 0);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_INFO, "sensor_disconnected", "sensor=light len=0");
}

/* A DATA record as gt_hub_accept would make it, for pushing to a sender. */
static gt_record light_record(uint32_t value)
{
    gt_record record;
    memset(&record, 0, sizeof record);
    record.type = GT_REC_DATA;
    record.sensor_id = GT_SENSOR_LIGHT;
    record.value = value;
    return record;
}

/* ---- HEL-12: the sender report reads the sender's own stats ---- */
static void test_hel12_sender_report_reads_stats(void)
{
    gt_hub_serve_ctx config = fresh_config();
    config.sender = gt_hub_sender_open_ops(fake_sock_ops(&fake), &fake);
    CHECK(config.sender != NULL);
    const gt_record record = light_record(100);
    unsigned last_push_events = 0;
    /* Invariant: push_index records have been pushed; the queue holds
     * GT_HUB_QUEUE_SLOTS, so only the last push is refused. */
    for (size_t push_index = 0; push_index <= GT_HUB_QUEUE_SLOTS; push_index++) {
        gt_hub_sender_push(config.sender, &record, &last_push_events);
    }
    gt_hub_log_sender_report(&config, last_push_events);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_ERROR, "hub_queue_full", "refused=1");
    gt_hub_sender_close(config.sender);
}

/* ---- HEL-13: a sender report with no events logs nothing ---- */
static void test_hel13_sender_report_no_events(void)
{
    gt_hub_serve_ctx config = fresh_config();
    config.sender = gt_hub_sender_open_ops(fake_sock_ops(&fake), &fake);
    CHECK(config.sender != NULL);
    gt_hub_log_sender_report(&config, 0);
    CHECK_EQ(book.count, 0);
    gt_hub_sender_close(config.sender);
}

/* ---- HEL-14: one duplicate-client line per marked connection ---- */
static void test_hel14_duplicate_clients(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_hub_log_duplicate_clients(&config, GT_SENSOR_SOIL, 0);
    CHECK_EQ(book.count, 0);
    gt_hub_log_duplicate_clients(&config, GT_SENSOR_SOIL, 2);
    CHECK_EQ(book.count, 2);
    check_line(0, GT_LOG_WARN, "sensor_duplicate_client", "sensor=soil");
    check_line(1, GT_LOG_WARN, "sensor_duplicate_client", "sensor=soil");
}

/* ---- HEL-15: an impossible read time logs counter and read_ms ----
 * The record was kept with the receive time (HAC-16); the line says which
 * reading it was and the read_ms it carried, so the bad clock value can be
 * traced back to the sensor. */
static void test_hel15_read_time_invalid_fields(void)
{
    gt_hub_serve_ctx config = fresh_config();
    gt_msg message = data_message(GT_SENSOR_LIGHT, 7, 300);
    message.read_ms = 5005;
    gt_hub_result result = { .events = GT_HUB_EV_READ_TIME_INVALID };
    gt_hub_log_hub_events(&config, &result, &message);
    CHECK_EQ(book.count, 1);
    check_line(0, GT_LOG_WARN, "reading_time_invalid", "sensor=light counter=7 read_ms=5005");
}

static const test_case_t tests[] = {
    { "HEL-01", "sensor ids map to their log names",       test_hel01_sensor_names },
    { "HEL-02", "a seq gap logs expected and got",         test_hel02_seq_gap_fields },
    { "HEL-03", "a duplicate logs expected and got",       test_hel03_duplicate_fields },
    { "HEL-04", "an invalid reading logs counter, value",  test_hel04_invalid_reading_fields },
    { "HEL-05", "new client + restart: two lines, in order", test_hel05_restart_two_lines },
    { "HEL-06", "no events or unknown bits log nothing",   test_hel06_no_or_unknown_events },
    { "HEL-07", "sender events log their stats, in order", test_hel07_sender_event_fields },
    { "HEL-08", "each timed-out sensor gets one line",     test_hel08_timeouts_per_sensor },
    { "HEL-09", "an empty timeout mask logs nothing",      test_hel09_no_timeouts },
    { "HEL-10", "a malformed frame is ipc_bad_message",    test_hel10_bad_frame_is_warn },
    { "HEL-11", "a hang-up is sensor_disconnected at INFO", test_hel11_hangup_is_info },
    { "HEL-12", "the sender report reads the sender's stats", test_hel12_sender_report_reads_stats },
    { "HEL-13", "a sender report with no events logs nothing", test_hel13_sender_report_no_events },
    { "HEL-14", "one duplicate-client line per marked one", test_hel14_duplicate_clients },
    { "HEL-15", "a bad read time logs counter and read_ms", test_hel15_read_time_invalid_fields },
};

int main(void)
{
    return RUN_TESTS(tests);
}
