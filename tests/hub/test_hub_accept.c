/* Unit tests for the hub's per-message logic (src/hub/hub.c): gt_hub_accept.
 *
 * Purpose: prove what the hub does with each decoded sensor message before
 * it is queued for storage (DESIGN.md Hub rows; Sensor-Pipeline.md Hub
 * contract and Hub steps). The record keeps the time the reading was
 * taken (receive time minus the age read_ms gives, PF-23) and leaves seq
 * at 0 for the sender (PF-01); out-of-range values, duplicates, counter
 * jumps, new connections, sensor restarts and impossible reading times
 * are each reported with their own event, and a counter jump also makes
 * a GAP record for the counters that never arrived (PF-26). A new hub
 * loaded with a dead hub's saved state judges each sensor's next counter
 * against it (step 2, path 3). Pure logic with the clocks passed in: no
 * sockets, no files, no waiting. Run under make test / asan / memcheck.
 * Implements HAC-01 through HAC-27.
 *
 * What these tests cannot prove: that the rx loop logs the events and
 * closes the older connection (HRX does), or that the sender stamps seq
 * (HSS does). Timeouts and sensor_resumed are HTO's. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "hub.h"

/* Times used throughout: wall clock in us since the epoch, monotonic in ms. */
#define WALL_START_US 1700000000000000ull
#define MONO_START_MS 5000ull

/* A message as gt_msg_decode would hand it over, with read_ms 0. */
static gt_msg make_msg(uint8_t type, uint8_t sensor_id, uint32_t counter, uint32_t value)
{
    gt_msg message = { .type = type, .sensor_id = sensor_id, .counter = counter,
                       .read_ms = 0, .value = value };
    return message;
}

/* Both clocks `step_ms` ms after the start, moving together. */
static gt_hub_clock clock_at(uint64_t step_ms)
{
    gt_hub_clock now = { .wall_us = WALL_START_US + step_ms * 1000u,
                         .mono_ms = MONO_START_MS + step_ms };
    return now;
}

/* Accept `message` as if it was read the moment it arrived (age 0), as in
 * normal operation: a copy gets read_ms = the arrival's monotonic time, cut
 * to 32 bits like a sensor does. HAC-01..12 use this so their times are the
 * receive time; HAC-14..18 set read_ms themselves. */
static gt_status accept_on_arrival(gt_hub *hub, uint32_t conn_id, const gt_msg *message,
                                   const gt_hub_clock *now, gt_hub_result *result)
{
    gt_msg read_on_arrival = *message;
    read_on_arrival.read_ms = (uint32_t)now->mono_ms;
    return gt_hub_accept(hub, conn_id, &read_on_arrival, now, result);
}

/* ---- HAC-01: first DATA becomes an unstamped record ----
 * The record carries the message's type, sensor and value, the wall-clock
 * receive time, and seq 0 for the sender to stamp. A sensor's very first
 * message is also its first on this connection: NEW_CLIENT only. */
static void test_hac01_first_data_record(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    CHECK(hub != NULL);
    const gt_msg message = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 1234);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &message, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.type, GT_REC_DATA);
    CHECK_EQ(result.record.sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(result.record.value, 1234);
    CHECK_EQ(result.record.seq, 0);
    CHECK(result.record.timestamp_us == WALL_START_US);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    CHECK(result.last_seen_us == 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-02: the next counter on the same connection is quiet ----
 * Each record gets its own receive time, and last_seen_us reports the
 * previous message's. */
static void test_hac02_next_counter_quiet(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg first = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 7, 100);
    const gt_msg second = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 8, 101);
    const gt_hub_clock first_at = clock_at(0);
    const gt_hub_clock second_at = clock_at(1000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &first, &first_at, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &second, &second_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.events, 0);
    CHECK_EQ(result.record.value, 101);
    CHECK(result.record.timestamp_us == second_at.wall_us);
    CHECK(result.last_seen_us == first_at.wall_us);
    gt_hub_destroy(hub);
}

/* ---- HAC-03: light above 65535 is reading_invalid ----
 * 65535 (direct sun, saturated) is real data and is kept; 65536 can't come
 * from a 16-bit sensor, so it is rejected and nothing is queued. */
static void test_hac03_light_range(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg at_max = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, GT_HUB_LIGHT_RAW_MAX);
    const gt_msg over_max = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 1, GT_HUB_LIGHT_RAW_MAX + 1);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &at_max, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(accept_on_arrival(hub, 1, &over_max, &now, &result), GT_ERR_CORRUPT);
    CHECK_EQ(result.has_record, 0);
    CHECK_EQ(result.events, GT_HUB_EV_READING_INVALID);
    gt_hub_destroy(hub);
}

/* ---- HAC-04: soil 0xFFFF is reading_invalid ----
 * 0xFFFF is the seesaw's error code; 0xFFFE, and a low open-air count
 * like 0, are stored (Sensor-Pipeline.md Decisions). */
static void test_hac04_soil_range(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg open_air = make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 0, 0);
    const gt_msg at_max = make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 1, GT_HUB_SOIL_RAW_MAX);
    const gt_msg error_code = make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 2, 0xFFFFu);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &open_air, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &at_max, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(accept_on_arrival(hub, 1, &error_code, &now, &result), GT_ERR_CORRUPT);
    CHECK_EQ(result.has_record, 0);
    CHECK_EQ(result.events, GT_HUB_EV_READING_INVALID);
    gt_hub_destroy(hub);
}

/* ---- HAC-05: an old counter on the same conn is a duplicate ----
 * After 10 and 11 the hub expects 12; a resent 11 is dropped (nothing to
 * queue) and reported with the counter the hub expected. A duplicate is
 * not an error to the caller. */
static void test_hac05_duplicate_dropped(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg ten = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 10, 500);
    const gt_msg eleven = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 11, 501);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &ten, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &eleven, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &eleven, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 0);
    CHECK_EQ(result.events, GT_HUB_EV_DUPLICATE);
    CHECK_EQ(result.expected_counter, 12);
    gt_hub_destroy(hub);
}

/* ---- HAC-06: a counter jump is queued and reported ----
 * 42 then 50: messages 43-49 were lost in transit (the kernel took them
 * but the hub never read them). 50 is still real data, so it is queued;
 * the jump is logged with the counter the hub expected, and the next one
 * after 50 is quiet again. */
static void test_hac06_counter_jump(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg before = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 42, 1);
    const gt_msg jumped = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 50, 2);
    const gt_msg after = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 51, 3);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &before, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &jumped, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.value, 2);
    CHECK_EQ(result.events, GT_HUB_EV_SEQ_GAP);
    CHECK_EQ(result.expected_counter, 43);
    CHECK_EQ(accept_on_arrival(hub, 1, &after, &now, &result), GT_OK);
    CHECK_EQ(result.events, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-07: a GAP message is stamped with the last DATA time ----
 * The sensor refused counters 65-90 (its ring overflowed while the hub
 * was down), then sent GAP{first=65, count=26}. The GAP record keeps the
 * count, and its time is when the last DATA (64) arrived: the earliest
 * the gap could have started (as PF-07 does for storage). The GAP covers
 * up to 90, so DATA 91 is quiet. */
static void test_hac07_gap_message_time(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg last_data = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 64, 10);
    const gt_msg gap = make_msg(GT_MSG_GAP, GT_SENSOR_LIGHT, 65, 26);
    const gt_msg next_data = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 91, 11);
    const gt_hub_clock last_data_at = clock_at(0);
    const gt_hub_clock gap_at = clock_at(90000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &last_data, &last_data_at, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &gap, &gap_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.type, GT_REC_GAP);
    CHECK_EQ(result.record.sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(result.record.value, 26);
    CHECK_EQ(result.record.seq, 0);
    CHECK(result.record.timestamp_us == last_data_at.wall_us);
    CHECK_EQ(result.events, 0);
    CHECK_EQ(accept_on_arrival(hub, 1, &next_data, &gap_at, &result), GT_OK);
    CHECK_EQ(result.events, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-08: a GAP with no earlier DATA is stamped now ----
 * A freshly started hub can get a GAP as the light sensor's first message
 * (the sensor buffered while the old hub was gone). There is no light
 * DATA time to use, so the receive time is used; a soil DATA that came
 * earlier must not lend its time. */
static void test_hac08_gap_without_data(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg soil_data = make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 0, 900);
    const gt_msg light_gap = make_msg(GT_MSG_GAP, GT_SENSOR_LIGHT, 0, 5);
    const gt_hub_clock soil_at = clock_at(0);
    const gt_hub_clock gap_at = clock_at(2000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &soil_data, &soil_at, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 2, &light_gap, &gap_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.type, GT_REC_GAP);
    CHECK(result.record.timestamp_us == gap_at.wall_us);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    gt_hub_destroy(hub);
}

/* ---- HAC-09: a reconnect that carries on is NEW_CLIENT only ----
 * The sensor's client lost its connection (say the hub closed it after a
 * bad packet) and reconnected with its counter intact: 20 on conn 1, then
 * 21 on conn 2. Same process, no loss, so no restart and no gap. */
static void test_hac09_reconnect_continues(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg on_old = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 20, 1);
    const gt_msg on_new = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 21, 2);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &on_old, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 2, &on_new, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    gt_hub_destroy(hub);
}

/* ---- HAC-10: a counter reset on a new conn is a restart ----
 * The light process died after counter 300 and the supervisor restarted
 * it: its first message, on a new connection, is counter 0. That reading
 * is real and is queued (not a duplicate), and the restart is reported
 * with the previous message's receive time; the new one is the record's
 * own time. No GAP record is made (Sensor-Pipeline.md Decisions). */
static void test_hac10_counter_reset_restart(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg before_crash = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 300, 1);
    const gt_msg after_restart = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 2);
    const gt_hub_clock crash_at = clock_at(0);
    const gt_hub_clock restart_at = clock_at(4000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &before_crash, &crash_at, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 2, &after_restart, &restart_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.type, GT_REC_DATA);
    CHECK(result.record.timestamp_us == restart_at.wall_us);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SENSOR_RESTART);
    CHECK(result.last_seen_us == crash_at.wall_us);
    gt_hub_destroy(hub);
}

/* ---- HAC-11: an invalid reading still moves the counter on ----
 * Counter 5 is out of range and rejected, but the sensor did send it, so
 * the hub expects 6 next: 6 is quiet, not a sensor_seq_gap. */
static void test_hac11_invalid_moves_counter(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg good = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 4, 10);
    const gt_msg invalid = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 5, GT_HUB_LIGHT_RAW_MAX + 1);
    const gt_msg next = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 6, 12);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &good, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &invalid, &now, &result), GT_ERR_CORRUPT);
    CHECK_EQ(accept_on_arrival(hub, 1, &next, &now, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.events, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-12: light and soil are tracked separately ----
 * Light on conn 1 sends 0, 1, 2 and soil on conn 2 sends 0, 1, all
 * interleaved. Each stream is contiguous on its own, so after each
 * sensor's first message (NEW_CLIENT) there is no event at all: soil's 0
 * is neither a duplicate of light's nor a restart. */
static void test_hac12_sensors_separate(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;
    /* Arrival order: L0 S0 L1 S1 L2. */
    const gt_msg arrivals[] = {
        make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 1), make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 0, 800),
        make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 1, 2), make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 1, 801),
        make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 2, 3),
    };
    const uint32_t conn_of[] = { 1, 2, 1, 2, 1 };
    const unsigned expected_events[] = { GT_HUB_EV_NEW_CLIENT, GT_HUB_EV_NEW_CLIENT, 0, 0, 0 };

    /* Invariant: arrivals[0..arrival_index-1] were each accepted with
     * exactly the event they should bring. */
    for (size_t arrival_index = 0; arrival_index < sizeof arrivals / sizeof arrivals[0];
         arrival_index++) {
        CHECK_EQ(accept_on_arrival(hub, conn_of[arrival_index], &arrivals[arrival_index], &now,
                                   &result), GT_OK);
        CHECK_EQ(result.has_record, 1);
        CHECK_EQ(result.events, expected_events[arrival_index]);
    }
    gt_hub_destroy(hub);
}

/* ---- HAC-13: bad arguments are rejected, result untouched ----
 * NULL pointers, and a type or sensor_id that gt_msg_decode would never
 * let through (sensor 0 "all" and 3 unknown; type 3 unknown), are
 * GT_ERR_INVAL. The result is pre-filled with a pattern and compared with
 * memcmp, because copying a struct with `=` isn't guaranteed to copy its
 * padding bytes. gt_hub_destroy(NULL) is safe. */
static void test_hac13_bad_args(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg good = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 1);
    const gt_msg bad_messages[] = {
        make_msg(GT_MSG_DATA, GT_SENSOR_ALL, 0, 1),
        make_msg(GT_MSG_DATA, 3, 0, 1),
        make_msg(3, GT_SENSOR_LIGHT, 0, 1),
    };
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;
    gt_hub_result pattern;
    memset(&pattern, 0x5A, sizeof pattern);
    memcpy(&result, &pattern, sizeof result);

    CHECK_EQ(gt_hub_accept(NULL, 1, &good, &now, &result), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_accept(hub, 1, NULL, &now, &result), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_accept(hub, 1, &good, NULL, &result), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_accept(hub, 1, &good, &now, NULL), GT_ERR_INVAL);
    /* Invariant: bad_messages[0..bad_index-1] were each rejected. */
    for (size_t bad_index = 0; bad_index < sizeof bad_messages / sizeof bad_messages[0];
         bad_index++) {
        CHECK_EQ(gt_hub_accept(hub, 1, &bad_messages[bad_index], &now, &result), GT_ERR_INVAL);
    }
    CHECK(memcmp(&result, &pattern, sizeof result) == 0);
    gt_hub_destroy(hub);
    gt_hub_destroy(NULL);
}

/* ---- HAC-14: a delayed DATA is stamped when it was read ----
 * The light process read counter 0 at monotonic 7000 ms, but the reading
 * waited in its ring (hub down) and arrived at 15000 ms: 8 s late. The
 * record's time is the read time, 8 s before the receive time, not the
 * receive time itself (PF-23). */
static void test_hac14_delayed_data_read_time(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_msg message = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 300);
    const gt_hub_clock read_at = clock_at(2000);
    const gt_hub_clock arrived_at = clock_at(10000);
    message.read_ms = (uint32_t)read_at.mono_ms;
    gt_hub_result result;

    CHECK_EQ(gt_hub_accept(hub, 1, &message, &arrived_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK(result.record.timestamp_us == read_at.wall_us);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    gt_hub_destroy(hub);
}

/* ---- HAC-15: read_ms across the 32-bit wrap still works ----
 * read_ms keeps only the low 32 bits of the monotonic ms, so it wraps to 0
 * every 49.7 days. Read 256 ms before the wrap (0xFFFFFF00) and received
 * 100 ms after it (2^32 + 100): the age is still 356 ms, because the hub
 * subtracts in 32-bit unsigned arithmetic, which wraps the same way. */
static void test_hac15_read_ms_wraps(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_msg message = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 300);
    message.read_ms = 0xFFFFFF00u;
    const gt_hub_clock arrived_at = { .wall_us = WALL_START_US,
                                      .mono_ms = (1ull << 32) + 100u };
    gt_hub_result result;

    CHECK_EQ(gt_hub_accept(hub, 1, &message, &arrived_at, &result), GT_OK);
    CHECK(result.record.timestamp_us == WALL_START_US - 356u * 1000u);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    gt_hub_destroy(hub);
}

/* ---- HAC-16: a read_ms from the future uses receive time ----
 * read_ms is 5 ms *after* the hub's own clock, which no real reading can
 * be. 32-bit subtraction turns that into an age of about 49.7 days; any
 * age of 2^31 ms (24.8 days) or more is treated as impossible. The
 * reading is still real data, so it is queued, but with the receive time,
 * and reported as reading_time_invalid. */
static void test_hac16_future_read_ms(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_msg message = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 300);
    const gt_hub_clock arrived_at = clock_at(0);
    message.read_ms = (uint32_t)(arrived_at.mono_ms + 5u);
    gt_hub_result result;

    CHECK_EQ(gt_hub_accept(hub, 1, &message, &arrived_at, &result), GT_OK);
    CHECK_EQ(result.has_record, 1);
    CHECK(result.record.timestamp_us == arrived_at.wall_us);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_READ_TIME_INVALID);
    gt_hub_destroy(hub);
}

/* ---- HAC-17: GAP starts at the delayed DATA's read time ----
 * DATA 64 was read at 2000 ms but arrived at 60000 ms; then GAP{65, 26}
 * arrives. The GAP starts at DATA 64's read time, the corrected time HAC-14
 * stores, not its late arrival. A GAP's own read_ms is not used (its time
 * comes from the last DATA, HAC-07), so even an impossible one raises no
 * reading_time_invalid. */
static void test_hac17_gap_after_delayed_data(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_msg last_data = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 64, 10);
    gt_msg gap = make_msg(GT_MSG_GAP, GT_SENSOR_LIGHT, 65, 26);
    const gt_hub_clock read_at = clock_at(2000);
    const gt_hub_clock data_arrived_at = clock_at(60000);
    const gt_hub_clock gap_arrived_at = clock_at(61000);
    last_data.read_ms = (uint32_t)read_at.mono_ms;
    gap.read_ms = (uint32_t)(gap_arrived_at.mono_ms + 5u);
    gt_hub_result result;

    CHECK_EQ(gt_hub_accept(hub, 1, &last_data, &data_arrived_at, &result), GT_OK);
    CHECK_EQ(gt_hub_accept(hub, 1, &gap, &gap_arrived_at, &result), GT_OK);
    CHECK_EQ(result.record.type, GT_REC_GAP);
    CHECK(result.record.timestamp_us == read_at.wall_us);
    CHECK_EQ(result.events, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-18: an age before the epoch uses receive time ----
 * After a boot with no network time the wall clock can be near 1970. A
 * 3 s age from a wall time of 1 s would go below 0 and wrap round to a
 * huge unsigned time, so the hub keeps the receive time instead and
 * reports reading_time_invalid. */
static void test_hac18_age_before_epoch(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_msg message = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 300);
    const gt_hub_clock arrived_at = { .wall_us = 1000000u, .mono_ms = MONO_START_MS + 3000u };
    message.read_ms = (uint32_t)MONO_START_MS;
    gt_hub_result result;

    CHECK_EQ(gt_hub_accept(hub, 1, &message, &arrived_at, &result), GT_OK);
    CHECK(result.record.timestamp_us == arrived_at.wall_us);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_READ_TIME_INVALID);
    gt_hub_destroy(hub);
}

/* ---- HAC-19: a jump on one conn also makes a GAP ----
 * As in HAC-06, DATA 42 arrives at t0 and then DATA 50 at t1: counters
 * 43-49 never reached the hub. Besides queuing 50, the hub now makes a GAP
 * for them, so the loss shows in the stored log and not only on stderr:
 * {GAP, light, 7 readings, seq 0}, stamped like a sensor's GAP with the
 * last DATA's time (HAC-07), the earliest the hole could have started.
 * The next counter, 51, makes no GAP. */
static void test_hac19_jump_makes_gap(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg before = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 42, 1);
    const gt_msg jumped = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 50, 2);
    const gt_msg after = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 51, 3);
    const gt_hub_clock before_at = clock_at(0);
    const gt_hub_clock jumped_at = clock_at(8000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &before, &before_at, &result), GT_OK);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(accept_on_arrival(hub, 1, &jumped, &jumped_at, &result), GT_OK);
    CHECK_EQ(result.has_jump_gap, 1);
    CHECK_EQ(result.jump_gap.type, GT_REC_GAP);
    CHECK_EQ(result.jump_gap.sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(result.jump_gap.value, 7);
    CHECK_EQ(result.jump_gap.seq, 0);
    CHECK(result.jump_gap.timestamp_us == before_at.wall_us);
    CHECK_EQ(result.has_record, 1);
    CHECK_EQ(result.record.type, GT_REC_DATA);
    CHECK_EQ(result.record.value, 2);
    CHECK_EQ(accept_on_arrival(hub, 1, &after, &jumped_at, &result), GT_OK);
    CHECK_EQ(result.has_jump_gap, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-20: a jump on a new conn makes a GAP ----
 * The sensor reconnected to the same hub (HAC-09's case) but frames 21-24
 * were lost with the old connection: 20 on conn 1, then 25 on conn 2.
 * NEW_CLIENT and SEQ_GAP, and a GAP of 4 readings. */
static void test_hac20_jump_on_new_conn(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg on_old = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 20, 1);
    const gt_msg on_new = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 25, 2);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &on_old, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 2, &on_new, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SEQ_GAP);
    CHECK_EQ(result.has_jump_gap, 1);
    CHECK_EQ(result.jump_gap.value, 4);
    CHECK_EQ(result.has_record, 1);
    gt_hub_destroy(hub);
}

/* ---- HAC-21: no jump, no GAP ----
 * None of these is a jump, so none makes a GAP: a sensor's first message
 * at 500 (no baseline yet, so nothing to compare), a restart back to 0
 * on a new conn (sensor_restart, still no GAP: the count is unknown), a
 * resent 0 (a duplicate), and DATA 91 after a sensor's own GAP {1, 90}
 * covered the hole already. */
static void test_hac21_no_jump_no_gap(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg first = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 500, 1);
    const gt_msg restarted = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 2);
    const gt_msg sensor_gap = make_msg(GT_MSG_GAP, GT_SENSOR_LIGHT, 1, 90);
    const gt_msg after_gap = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 91, 3);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &first, &now, &result), GT_OK);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(accept_on_arrival(hub, 2, &restarted, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SENSOR_RESTART);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(accept_on_arrival(hub, 2, &restarted, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_DUPLICATE);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(accept_on_arrival(hub, 2, &sensor_gap, &now, &result), GT_OK);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(accept_on_arrival(hub, 2, &after_gap, &now, &result), GT_OK);
    CHECK_EQ(result.events, 0);
    CHECK_EQ(result.has_jump_gap, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-22: an invalid reading that jumps keeps the GAP ----
 * DATA 4, then an out-of-range DATA 8. The reading itself is rejected as
 * before (reading_invalid, nothing queued for it), but counters 5-7 were
 * still lost on the way, so the jump GAP of 3 is made all the same. */
static void test_hac22_invalid_jump_keeps_gap(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    const gt_msg good = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 4, 10);
    const gt_msg invalid = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 8, GT_HUB_LIGHT_RAW_MAX + 1);
    const gt_hub_clock now = clock_at(0);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &good, &now, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(hub, 1, &invalid, &now, &result), GT_ERR_CORRUPT);
    CHECK_EQ(result.events, GT_HUB_EV_SEQ_GAP | GT_HUB_EV_READING_INVALID);
    CHECK_EQ(result.has_record, 0);
    CHECK_EQ(result.has_jump_gap, 1);
    CHECK_EQ(result.jump_gap.value, 3);
    gt_hub_destroy(hub);
}

/* The old hub of HAC-23..26: light sends DATA 42 at 0 ms and DATA 43 at
 * 1000 ms on conn 1; soil never connects. Its saved state goes in
 * *state_out. Returns the clock of DATA 43, the light's last message. */
static gt_hub_clock save_after_42_43(gt_hub_state *state_out)
{
    gt_hub *old_hub = gt_hub_create(MONO_START_MS);
    const gt_msg forty_two = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 42, 1);
    const gt_msg forty_three = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 43, 2);
    const gt_hub_clock first_at = clock_at(0);
    const gt_hub_clock last_at = clock_at(1000);
    gt_hub_result result;
    CHECK_EQ(accept_on_arrival(old_hub, 1, &forty_two, &first_at, &result), GT_OK);
    CHECK_EQ(accept_on_arrival(old_hub, 1, &forty_three, &last_at, &result), GT_OK);
    CHECK_EQ(gt_hub_save_state(old_hub, state_out), GT_OK);
    gt_hub_destroy(old_hub);
    return last_at;
}

/* A new hub started at 60000 ms with `saved` loaded. */
static gt_hub *new_hub_with(const gt_hub_state *saved)
{
    gt_hub *new_hub = gt_hub_create(MONO_START_MS + 60000u);
    CHECK(new_hub != NULL);
    CHECK_EQ(gt_hub_load_state(new_hub, saved, MONO_START_MS + 60000u), GT_OK);
    return new_hub;
}

/* ---- HAC-23: saved state holds what the hub knows ----
 * After DATA 42 and 43, light is known, expects 44, has data read at
 * 43's time, and was last seen then. Soil sent nothing: not known. */
static void test_hac23_save_state(void)
{
    gt_hub_state saved;
    const gt_hub_clock last_at = save_after_42_43(&saved);
    const gt_hub_sensor_state *light = &saved.sensors[GT_SENSOR_LIGHT];
    CHECK_EQ(light->known, 1);
    CHECK(light->expected_counter == 44);
    CHECK_EQ(light->has_data, 1);
    CHECK(light->last_data_us == last_at.wall_us);
    CHECK(light->last_seen_us == last_at.wall_us);
    CHECK_EQ(saved.sensors[GT_SENSOR_SOIL].known, 0);
}

/* ---- HAC-24: a loaded hub carries on with no event ----
 * The light sensor's ring held its readings while the hub was replaced, so
 * its first message to the new hub is 44, the one expected: NEW_CLIENT (a
 * new connection) and nothing else, no jump GAP. */
static void test_hac24_loaded_hub_carries_on(void)
{
    gt_hub_state saved;
    save_after_42_43(&saved);
    gt_hub *hub = new_hub_with(&saved);
    const gt_msg next = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 44, 3);
    const gt_hub_clock now = clock_at(61000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &next, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    CHECK_EQ(result.has_jump_gap, 0);
    CHECK_EQ(result.has_record, 1);
    gt_hub_destroy(hub);
}

/* ---- HAC-25: a loaded hub sees the lost messages ----
 * Path 3: 44-49 were in the old hub's socket when it was killed, so the
 * new hub's first light message is 50. It is judged against the saved 44:
 * NEW_CLIENT | SEQ_GAP, and a jump GAP of 6 stamped with the saved last
 * DATA time (43's), where the hole began. Before step 2 it was quiet. */
static void test_hac25_loaded_hub_sees_jump(void)
{
    gt_hub_state saved;
    const gt_hub_clock last_at = save_after_42_43(&saved);
    gt_hub *hub = new_hub_with(&saved);
    const gt_msg jumped = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 50, 4);
    const gt_hub_clock now = clock_at(61000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &jumped, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SEQ_GAP);
    CHECK(result.expected_counter == 44);
    CHECK_EQ(result.has_jump_gap, 1);
    CHECK(result.jump_gap.value == 6);
    CHECK(result.jump_gap.timestamp_us == last_at.wall_us);
    gt_hub_destroy(hub);
}

/* ---- HAC-26: loaded hub sees a restart; unknown is fresh ----
 * Light comes back at counter 0 (its process restarted too):
 * NEW_CLIENT | SENSOR_RESTART, reported with the saved last-seen time.
 * Soil wasn't in the saved state, so its first message (500) is just
 * NEW_CLIENT, as on a fresh hub. */
static void test_hac26_loaded_restart_unknown_fresh(void)
{
    gt_hub_state saved;
    const gt_hub_clock last_at = save_after_42_43(&saved);
    gt_hub *hub = new_hub_with(&saved);
    const gt_msg restarted = make_msg(GT_MSG_DATA, GT_SENSOR_LIGHT, 0, 5);
    const gt_msg soil_first = make_msg(GT_MSG_DATA, GT_SENSOR_SOIL, 500, 800);
    const gt_hub_clock now = clock_at(61000);
    gt_hub_result result;

    CHECK_EQ(accept_on_arrival(hub, 1, &restarted, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT | GT_HUB_EV_SENSOR_RESTART);
    CHECK(result.last_seen_us == last_at.wall_us);
    CHECK_EQ(accept_on_arrival(hub, 2, &soil_first, &now, &result), GT_OK);
    CHECK_EQ(result.events, GT_HUB_EV_NEW_CLIENT);
    CHECK_EQ(result.has_jump_gap, 0);
    gt_hub_destroy(hub);
}

/* ---- HAC-27: save and load reject NULL arguments ----
 * GT_ERR_INVAL, and save leaves *state_out untouched. */
static void test_hac27_state_null_args(void)
{
    gt_hub *hub = gt_hub_create(MONO_START_MS);
    gt_hub_state state;
    gt_hub_state pattern;
    memset(&pattern, 0x5A, sizeof pattern);
    memcpy(&state, &pattern, sizeof state);

    CHECK_EQ(gt_hub_save_state(NULL, &state), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_save_state(hub, NULL), GT_ERR_INVAL);
    CHECK(memcmp(&state, &pattern, sizeof state) == 0);
    CHECK_EQ(gt_hub_load_state(NULL, &state, MONO_START_MS), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_load_state(hub, NULL, MONO_START_MS), GT_ERR_INVAL);
    gt_hub_destroy(hub);
}

static const test_case_t tests[] = {
    {"HAC-01", "first DATA becomes an unstamped record", test_hac01_first_data_record},
    {"HAC-02", "next counter on the same conn is quiet", test_hac02_next_counter_quiet},
    {"HAC-03", "light above 65535 is reading_invalid", test_hac03_light_range},
    {"HAC-04", "soil 0xFFFF is reading_invalid", test_hac04_soil_range},
    {"HAC-05", "old counter on the same conn is a duplicate", test_hac05_duplicate_dropped},
    {"HAC-06", "a counter jump is queued and reported", test_hac06_counter_jump},
    {"HAC-07", "GAP message stamped with last DATA time", test_hac07_gap_message_time},
    {"HAC-08", "a GAP with no earlier DATA is stamped now", test_hac08_gap_without_data},
    {"HAC-09", "reconnect that carries on is NEW_CLIENT", test_hac09_reconnect_continues},
    {"HAC-10", "a counter reset on a new conn is a restart", test_hac10_counter_reset_restart},
    {"HAC-11", "an invalid reading still moves the counter", test_hac11_invalid_moves_counter},
    {"HAC-12", "light and soil are tracked separately", test_hac12_sensors_separate},
    {"HAC-13", "bad arguments are rejected, result untouched", test_hac13_bad_args},
    {"HAC-14", "a delayed DATA is stamped when it was read", test_hac14_delayed_data_read_time},
    {"HAC-15", "read_ms across the 32-bit wrap still works", test_hac15_read_ms_wraps},
    {"HAC-16", "a read_ms from the future uses receive time", test_hac16_future_read_ms},
    {"HAC-17", "GAP starts at the delayed DATA's read time", test_hac17_gap_after_delayed_data},
    {"HAC-18", "an age before the epoch uses receive time", test_hac18_age_before_epoch},
    {"HAC-19", "a jump on one conn also makes a GAP", test_hac19_jump_makes_gap},
    {"HAC-20", "a jump on a new conn makes a GAP", test_hac20_jump_on_new_conn},
    {"HAC-21", "no jump, no GAP", test_hac21_no_jump_no_gap},
    {"HAC-22", "an invalid reading that jumps keeps the GAP", test_hac22_invalid_jump_keeps_gap},
    {"HAC-23", "saved state holds what the hub knows", test_hac23_save_state},
    {"HAC-24", "a loaded hub carries on with no event", test_hac24_loaded_hub_carries_on},
    {"HAC-25", "a loaded hub sees the lost messages", test_hac25_loaded_hub_sees_jump},
    {"HAC-26", "loaded hub sees a restart; unknown is fresh", test_hac26_loaded_restart_unknown_fresh},
    {"HAC-27", "save and load reject NULL arguments", test_hac27_state_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
