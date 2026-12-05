/* The soil_sensor process's loop (see soil_loop.h).
 *
 * Purpose: turns the soil driver, the health tracker and the IPC client
 * into one schedule. Each tick it (1) opens the sensor if it isn't open
 * yet, (2) probes an offline sensor, (3) takes the reading that is due,
 * and (4) pumps the client. It makes no system calls itself: the bus comes
 * from cfg.bus_open, the hub is the client's socket ops, and every event
 * goes to cfg.log, so tests drive all of it with fakes and a made-up clock.
 *
 * Failure handling (DESIGN.md failure-mode table, Sensor rows):
 *   - a failed read (the driver already retried) logs i2c_read_error and
 *     sends nothing; the 10th in a row logs sensor_offline;
 *   - while offline, scheduled readings are skipped and the sensor is
 *     probed with gt_soil_reinit every 5 s (GT_HEALTH_RETRY_MS), not every
 *     60 s, so a replug comes back within ~5 s: sensor_reinit, then
 *     sensor_online;
 *   - a sensor that can't be opened at startup logs i2c_open_error and
 *     sensor_offline, and the open is retried every 5 s instead of exiting;
 *   - a tick that finds whole periods have passed logs sample_overrun and
 *     skips those slots instead of reading in a burst;
 *   - every slot that took no reading (failed read, offline, sensor not
 *     open yet, or skipped by an overrun) is counted, and goes out as one
 *     GAP message just before the next reading (PF-24), so the log shows
 *     the loss and the counter counts slots.
 *
 * Jitter (SoakTargets.md C2): each read tried adds its lateness to a 60 min
 * sample_stats window, logged when the window ends; gt_soil_loop_finish
 * logs the partial window and sends any pending GAP at stop. */
#include "soil_loop.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "ipc_sock.h"
#include "missed_slots.h"
#include "sample_stats.h"
#include "sensor_health.h"
#include "soil_sensor.h"

struct gt_soil_loop {
    gt_soil_loop_cfg cfg;
    gt_ipc_client   *client;
    gt_soil_sensor  *sensor;        /* NULL until an open succeeds */
    gt_health        health;        /* read failures of the open sensor */
    uint64_t         next_due_ms;   /* when the next scheduled reading is due */
    uint64_t         next_open_ms;  /* when to retry a failed open */
    int              open_failed;   /* sensor_offline was logged for a failed open */
    uint32_t         counter;       /* sensor-side counter of the next reading */
    gt_missed_slots  missed;        /* slots skipped since the last reading (PF-24) */
    gt_sample_stats  jitter;        /* this window's read lateness (C2) */
};

/* Pass one event to the caller's log callback; NULL fields become "". */
static void log_event(const gt_soil_loop *loop, gt_log_level level, const char *event,
                      const char *fields)
{
    loop->cfg.log(loop->cfg.log_ctx, level, event, fields != NULL ? fields : "");
}

/* Log a health transition, if there was one (sensor_offline / sensor_online). */
static void log_health_event(const gt_soil_loop *loop, gt_health_event health_event)
{
    const char *name = gt_health_event_name(health_event);
    if (name != NULL) {
        log_event(loop, health_event == GT_HEALTH_EV_OFFLINE ? GT_LOG_WARN : GT_LOG_INFO,
                  name, NULL);
    }
}

/* Log the IPC client's event flags (see ipc.h). `events` is a bit set, so
 * more than one can be logged from the same call. */
static void log_ipc_events(const gt_soil_loop *loop, unsigned events)
{
    if (events & GT_IPC_EV_DISCONNECT) {
        log_event(loop, GT_LOG_WARN, "ipc_disconnect", NULL);
    }
    if (events & GT_IPC_EV_RECONNECT) {
        log_event(loop, GT_LOG_INFO, "ipc_reconnect", NULL);
    }
    if (events & GT_IPC_EV_OVERFLOW) {
        gt_ipc_stats stats = { 0 };
        char fields[32];
        gt_ipc_client_stats(loop->client, &stats);
        snprintf(fields, sizeof fields, "refused=%" PRIu32, stats.refused);
        log_event(loop, GT_LOG_WARN, "ipc_overflow", fields);
    }
}

/* Create the loop; it owns `client` from here on (see soil_loop.h). */
gt_soil_loop *gt_soil_loop_create(const gt_soil_loop_cfg *cfg, gt_ipc_client *client,
                                  uint64_t now_ms)
{
    if (client == NULL) {
        return NULL;
    }
    if (cfg == NULL || cfg->period_ms == 0 || cfg->bus_open == NULL || cfg->log == NULL) {
        gt_ipc_client_close(client);
        return NULL;
    }

    gt_soil_loop *loop = calloc(1, sizeof *loop);
    if (loop == NULL) {
        gt_ipc_client_close(client);
        return NULL;
    }
    loop->cfg = *cfg;
    loop->client = client;
    loop->next_due_ms = now_ms;
    loop->next_open_ms = now_ms;
    gt_health_init(&loop->health);
    gt_missed_init(&loop->missed);
    gt_sample_stats_init(&loop->jitter, GT_SOIL_STATS_WINDOW_MS, now_ms);
    return loop;
}

/* Open the sensor. On failure, log i2c_open_error (and sensor_offline the
 * first time) and retry GT_HEALTH_RETRY_MS later. On success after a
 * failure, log sensor_online. The open runs the full init, so no separate
 * reinit is needed. */
static void try_open(gt_soil_loop *loop, uint64_t now_ms)
{
    gt_i2c_bus bus;
    gt_soil_sensor *sensor = NULL;
    if (loop->cfg.bus_open(loop->cfg.bus_ctx, &bus) == GT_OK) {
        sensor = gt_soil_open_bus(bus);   /* closes the bus itself on failure */
    }

    if (sensor == NULL) {
        log_event(loop, GT_LOG_WARN, "i2c_open_error", NULL);
        if (!loop->open_failed) {
            log_event(loop, GT_LOG_WARN, "sensor_offline", NULL);
            loop->open_failed = 1;
        }
        loop->next_open_ms = now_ms + GT_HEALTH_RETRY_MS;
        return;
    }

    loop->sensor = sensor;
    gt_health_init(&loop->health);
    if (loop->open_failed) {
        log_event(loop, GT_LOG_INFO, "sensor_online", NULL);
        loop->open_failed = 0;
    }
}

/* Probe an offline sensor by re-running its init: a replugged or
 * browned-out board needs that anyway before its readings can be trusted.
 * The health tracker turns a good probe into sensor_online. */
static void probe_offline(gt_soil_loop *loop, uint64_t now_ms)
{
    gt_status status = gt_soil_reinit(loop->sensor);
    if (status == GT_OK) {
        log_event(loop, GT_LOG_INFO, "sensor_reinit", NULL);
    } else {
        log_event(loop, GT_LOG_WARN, GT_HEALTH_I2C_READ_ERROR, NULL);
    }
    log_health_event(loop, gt_health_record(&loop->health, status, now_ms));
}

/* Hand one message to the client, move the counter past the readings it
 * stands for (1 for a DATA, `value` for a GAP) and log the client's
 * events. The counter moves when the client took it (OK) and when it
 * refused it (FULL): a refused message is counted into the client's
 * overflow GAP, which covers its counters. */
static void hand_to_client(gt_soil_loop *loop, const gt_msg *message, uint64_t now_ms)
{
    unsigned events = 0;
    gt_status sent = gt_ipc_client_send(loop->client, message, now_ms, &events);
    if (sent == GT_OK || sent == GT_ERR_FULL) {
        loop->counter += message->type == GT_MSG_GAP ? message->value : 1u;
    }
    log_ipc_events(loop, events);
}

/* Read the sensor for the slot due at slot_ms and send the reading as
 * {DATA, SOIL, counter, read_ms, raw}, where read_ms is this tick's
 * monotonic time cut to 32 bits (when the read happened, PF-23). Any slots
 * skipped since the last reading go first, as one GAP starting at the
 * current counter (PF-24). A failed read logs i2c_read_error and sends
 * nothing now; its slot joins the next GAP. Either way the read's
 * lateness, now_us minus slot_ms in µs, goes into the jitter window. */
static void take_reading(gt_soil_loop *loop, uint64_t now_ms, uint64_t now_us, uint64_t slot_ms)
{
    gt_sample_stats_add(&loop->jitter, (int64_t)(now_us - slot_ms * 1000u));
    uint32_t raw = 0;
    gt_status status = gt_soil_read(loop->sensor, &raw);
    if (status != GT_OK) {
        log_event(loop, GT_LOG_WARN, GT_HEALTH_I2C_READ_ERROR, NULL);
    }
    log_health_event(loop, gt_health_record(&loop->health, status, now_ms));
    if (status != GT_OK) {
        gt_missed_add(&loop->missed, 1, slot_ms);
        return;
    }

    gt_msg gap;
    if (gt_missed_take_gap(&loop->missed, GT_SENSOR_SOIL, loop->counter, &gap)) {
        hand_to_client(loop, &gap, now_ms);
    }
    gt_msg message = {
        .type = GT_MSG_DATA, .sensor_id = GT_SENSOR_SOIL,
        .counter = loop->counter, .read_ms = (uint32_t)now_ms, .value = raw,
    };
    hand_to_client(loop, &message, now_ms);
}

/* If a reading is due, advance the schedule by one period (after skipping
 * any whole periods already missed) and take it, unless the sensor is
 * closed or offline. The schedule stays anchored to the create time, so a
 * late tick never shifts later readings. The overrun's skipped slots, and
 * this slot if the sensor is closed or offline, are added to the missed
 * tracker with the time the first of them was due. */
static void sample_if_due(gt_soil_loop *loop, uint64_t now_ms, uint64_t now_us)
{
    if (now_ms < loop->next_due_ms) {
        return;
    }
    uint64_t period_ms = loop->cfg.period_ms;
    uint64_t late_ms = now_ms - loop->next_due_ms;
    if (late_ms >= period_ms) {
        uint64_t skipped = late_ms / period_ms;
        char fields[32];
        snprintf(fields, sizeof fields, "skipped=%" PRIu64, skipped);
        log_event(loop, GT_LOG_WARN, "sample_overrun", fields);
        gt_missed_add(&loop->missed, skipped > UINT32_MAX ? UINT32_MAX : (uint32_t)skipped,
                      loop->next_due_ms);
        loop->next_due_ms += skipped * period_ms;
    }
    uint64_t slot_ms = loop->next_due_ms;
    loop->next_due_ms += period_ms;

    if (loop->sensor != NULL && loop->health.state == GT_HEALTH_ONLINE) {
        take_reading(loop, now_ms, now_us, slot_ms);
    } else {
        gt_missed_add(&loop->missed, 1, slot_ms);
    }
}

/* Log the driver's read totals since open as `i2c_stats reads=N
 * first_fail=F failed=S` (DESIGN.md "I2C read failure rate"), so the soak
 * report can take first_fail / reads and failed / reads from the last line
 * a run logged. Nothing while the sensor isn't open or before its first
 * read. */
static void log_i2c_stats(const gt_soil_loop *loop)
{
    gt_i2c_read_counts counts;
    gt_soil_read_counts(loop->sensor, &counts);
    if (counts.reads == 0) {
        return;
    }
    char fields[80];
    snprintf(fields, sizeof fields, "reads=%" PRIu32 " first_fail=%" PRIu32 " failed=%" PRIu32,
             counts.reads, counts.first_fail, counts.failed);
    log_event(loop, GT_LOG_INFO, "i2c_stats", fields);
}

/* Log the jitter window's sample_stats line (none for a window with no
 * reads) and start the next window at now_ms; then the i2c_stats line, so
 * both come once per window and once at stop. */
static void log_stats_line(gt_soil_loop *loop, uint64_t now_ms)
{
    char fields[96];
    if (gt_sample_stats_take_line(&loop->jitter, now_ms, fields, sizeof fields)) {
        log_event(loop, GT_LOG_INFO, "sample_stats", fields);
    }
    log_i2c_stats(loop);
}

/* One pass of the loop, without µs (see soil_loop.h). */
gt_status gt_soil_loop_tick(gt_soil_loop *loop, uint64_t now_ms)
{
    return gt_soil_loop_tick_us(loop, now_ms, now_ms * 1000u);
}

/* One pass of the loop (see soil_loop.h for the order). */
gt_status gt_soil_loop_tick_us(gt_soil_loop *loop, uint64_t now_ms, uint64_t now_us)
{
    if (loop == NULL) {
        return GT_ERR_INVAL;
    }
    /* Close the window before this tick's read, so the read lands in the next one. */
    if (gt_sample_stats_window_due(&loop->jitter, now_ms)) {
        log_stats_line(loop, now_ms);
    }

    /* Close the window before this tick's read, so the read lands in the next one. */
    if (gt_sample_stats_window_due(&loop->jitter, now_ms)) {
        log_stats_line(loop, now_ms);
    }

    /* Close the window before this tick's read, so the read lands in the next one. */
    if (gt_sample_stats_window_due(&loop->jitter, now_ms)) {
        log_stats_line(loop, now_ms);
    }

    if (loop->sensor == NULL) {
        if (now_ms >= loop->next_open_ms) {
            try_open(loop, now_ms);
        }
    } else if (loop->health.state == GT_HEALTH_OFFLINE &&
               gt_health_should_read(&loop->health, now_ms)) {
        probe_offline(loop, now_ms);
    }

    sample_if_due(loop, now_ms, now_us);

    unsigned events = 0;
    gt_ipc_client_pump(loop->client, now_ms, &events);
    log_ipc_events(loop, events);
    return GT_OK;
}

/* Log the partial jitter window and send any pending GAP at stop (see
 * soil_loop.h). */
void gt_soil_loop_finish(gt_soil_loop *loop, uint64_t now_ms)
{
    if (loop == NULL) {
        return;
    }
    log_stats_line(loop, now_ms);
    /* Slots skipped since the last reading would otherwise die with the
     * process (the rest of loss path 1): send them as one GAP now. */
    gt_msg gap;
    if (gt_missed_take_gap(&loop->missed, GT_SENSOR_SOIL, loop->counter, &gap)) {
        hand_to_client(loop, &gap, now_ms);
    }
}

/* The counter the next reading will carry (soil_loop.h). NULL-safe. */
uint32_t gt_soil_loop_counter(const gt_soil_loop *loop)
{
    return loop != NULL ? loop->counter : 0;
}

/* Log the partial jitter window and send any pending GAP at stop (see
 * soil_loop.h). */
void gt_soil_loop_finish(gt_soil_loop *loop, uint64_t now_ms)
{
    if (loop == NULL) {
        return;
    }
    log_stats_line(loop, now_ms);
    /* Slots skipped since the last reading would otherwise die with the
     * process (the rest of loss path 1): send them as one GAP now. */
    gt_msg gap;
    if (gt_missed_take_gap(&loop->missed, GT_SENSOR_SOIL, loop->counter, &gap)) {
        hand_to_client(loop, &gap, now_ms);
    }
}

/* Close the sensor and the client, then free the loop. NULL-safe. */
void gt_soil_loop_destroy(gt_soil_loop *loop)
{
    if (loop == NULL) {
        return;
    }
    gt_soil_close(loop->sensor);
    gt_ipc_client_close(loop->client);
    free(loop);
}
