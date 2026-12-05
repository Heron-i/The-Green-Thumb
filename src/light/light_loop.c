/* The light process's loop (see light_loop.h).
 *
 * Purpose: one tick of the light sensor process, as pure logic over the
 * driver (light_sensor.c), the health tracker (sensor_health.c) and the
 * IPC client (ipc_client.c). It makes no system calls and reads no clock:
 * time is passed in, every bus and socket call goes through those modules'
 * seams, and every event goes to the caller's log callback. That is what
 * lets tests/light/test_light_loop.c run it against fake_i2c and fake_sock.
 *
 * Not here: sleeping until the next due time, signals, opening the sensor
 * and the client, and writing lines to stderr. Those are
 * light_sensor_main.c's. */
#include "light_loop.h"

#include <stdio.h>

/* The BH1750's clipped value: direct sun. Still real data (DESIGN.md
 * Sensor (light) row), so it is sent and flagged with light_saturated. */
#define LIGHT_SATURATED_RAW 0xFFFFu

/* One client event flag and the log line it becomes. */
typedef struct {
    unsigned     flag;
    gt_log_level level;
    const char  *event;
} ipc_event_line;

/* The client's GT_IPC_EV_* flags, in the order their lines are logged. */
static const ipc_event_line ipc_event_lines[] = {
    { GT_IPC_EV_DISCONNECT, GT_LOG_WARN, "ipc_disconnect" },
    { GT_IPC_EV_RECONNECT,  GT_LOG_INFO, "ipc_reconnect" },
    { GT_IPC_EV_OVERFLOW,   GT_LOG_WARN, "ipc_overflow" },
};

/* 1 if `ctx` names everything the loop uses: a sensor, a client and a log
 * callback (log_ctx may be NULL). */
static int ctx_usable(const gt_light_loop_ctx *ctx)
{
    if (ctx == NULL) {
        return 0;
    }
    return ctx->sensor != NULL && ctx->client != NULL && ctx->log != NULL;
}

/* Set up `loop` (see light_loop.h): online, counter 0, first reading due
 * now. Nothing is written to *loop unless every argument is usable. */
gt_status gt_light_loop_init(gt_light_loop *loop, const gt_light_loop_ctx *ctx, uint64_t now_ms)
{
    if (loop == NULL || !ctx_usable(ctx)) {
        return GT_ERR_INVAL;
    }
    loop->ctx = *ctx;
    gt_health_init(&loop->health);
    loop->counter = 0;
    loop->next_due_ms = now_ms;
    gt_missed_init(&loop->missed);
    gt_sample_stats_init(&loop->jitter, GT_LIGHT_STATS_WINDOW_MS, now_ms);
    return GT_OK;
}

/* Hand one line to the caller's log callback. */
static void log_event(const gt_light_loop *loop, gt_log_level level, const char *event,
                      const char *fields)
{
    loop->ctx.log(loop->ctx.log_ctx, level, event, fields);
}

/* The offline probe: a good read means the chip answers again, but a
 * replugged chip has lost its mode, so that value is stale. Re-run the
 * init (sensor_reinit once it goes through), then read again, and return
 * that read's result. A failed read or a NACKed init is a failed probe.
 * Only the read after the reinit is counted in i2c_stats: it is the slot's
 * sample, from an initialized chip. The first read is a liveness check and
 * produces no sample, so it is uncounted (DESIGN.md "I2C read failure rate"). */
static gt_status probe_offline(const gt_light_loop *loop, uint32_t *raw_out)
{
    gt_status status = gt_light_read_uncounted(loop->ctx.sensor, raw_out);
    if (status == GT_OK) {
        status = gt_light_reinit(loop->ctx.sensor);
    }
    if (status == GT_OK) {
        log_event(loop, GT_LOG_INFO, "sensor_reinit", NULL);
        status = gt_light_read(loop->ctx.sensor, raw_out);
    }
    return status;
}

/* Log a health transition: sensor_offline at WARN, sensor_online at INFO,
 * nothing for GT_HEALTH_EV_NONE. */
static void log_health_event(const gt_light_loop *loop, gt_health_event event)
{
    const char *name = gt_health_event_name(event);
    if (name != NULL) {
        log_event(loop, event == GT_HEALTH_EV_OFFLINE ? GT_LOG_WARN : GT_LOG_INFO, name, NULL);
    }
}

/* Take this tick's reading (a probe while offline), feed the result to the
 * health tracker and log what happened: i2c_read_error for a failure, then
 * any transition. Returns 1 with *raw_out set if there is a value to send. */
static int take_reading(gt_light_loop *loop, uint64_t now_ms, uint32_t *raw_out)
{
    gt_status status = loop->health.state == GT_HEALTH_OFFLINE
                           ? probe_offline(loop, raw_out)
                           : gt_light_read(loop->ctx.sensor, raw_out);
    if (status != GT_OK) {
        log_event(loop, GT_LOG_WARN, GT_HEALTH_I2C_READ_ERROR, NULL);
    }
    log_health_event(loop, gt_health_record(&loop->health, status, now_ms));
    return status == GT_OK;
}

/* Hand one message to the client and move the counter past the readings
 * it stands for: 1 for a DATA, `value` for a GAP. The counter moves when
 * the client took it (OK) and when it refused it (FULL): a refused message
 * is counted into the client's overflow GAP, which covers its counters.
 * Returns the client's GT_IPC_EV_* flags. */
static unsigned hand_to_client(gt_light_loop *loop, const gt_msg *message, uint64_t now_ms)
{
    unsigned events = 0;
    gt_status status = gt_ipc_client_send(loop->ctx.client, message, now_ms, &events);
    if (status == GT_OK || status == GT_ERR_FULL) {
        loop->counter += message->type == GT_MSG_GAP ? message->value : 1u;
    }
    return events;
}

/* Send `raw` as one DATA message with the next counter and read_ms = the
 * tick's monotonic time cut to 32 bits (when it was read, PF-23), logging
 * light_saturated first for a clipped value. Any slots skipped since the
 * last reading go first, as one GAP starting at the current counter
 * (PF-24), so the hub sees GAP then DATA and every counter is covered.
 * Returns the client's GT_IPC_EV_* flags from both sends. */
static unsigned send_reading(gt_light_loop *loop, uint32_t raw, uint64_t now_ms)
{
    if (raw == LIGHT_SATURATED_RAW) {
        log_event(loop, GT_LOG_INFO, "light_saturated", NULL);
    }
    unsigned events = 0;
    gt_msg gap;
    if (gt_missed_take_gap(&loop->missed, GT_SENSOR_LIGHT, loop->counter, &gap)) {
        events |= hand_to_client(loop, &gap, now_ms);
    }
    const gt_msg message = { .type = GT_MSG_DATA, .sensor_id = GT_SENSOR_LIGHT,
                             .counter = loop->counter, .read_ms = (uint32_t)now_ms,
                             .value = raw };
    events |= hand_to_client(loop, &message, now_ms);
    return events;
}

/* ipc_overflow's fields: "refused=N", the client's total refused so far,
 * written into buf. */
static const char *overflow_fields(const gt_light_loop *loop, char *buf, size_t size)
{
    gt_ipc_stats stats = { 0 };
    gt_ipc_client_stats(loop->ctx.client, &stats);
    snprintf(buf, size, "refused=%lu", (unsigned long)stats.refused);
    return buf;
}

/* Log one line per GT_IPC_EV_* flag set in `events`. */
static void log_ipc_events(const gt_light_loop *loop, unsigned events)
{
    const size_t line_count = sizeof ipc_event_lines / sizeof ipc_event_lines[0];
    /* Invariant: every flag in ipc_event_lines[0..line_index-1] set in events is logged. */
    for (size_t line_index = 0; line_index < line_count; line_index++) {
        const ipc_event_line *line = &ipc_event_lines[line_index];
        if ((events & line->flag) == 0) {
            continue;
        }
        char fields[32];
        log_event(loop, line->level, line->event,
                  line->flag == GT_IPC_EV_OVERFLOW ? overflow_fields(loop, fields, sizeof fields)
                                                   : NULL);
    }
}

/* After a due tick, move the due time on by one period. If now_ms is
 * already at or past that too, the tick ran late (a slow bus, a stalled
 * process): skip every slot it missed rather than reading them in a burst,
 * keep the due time on the original grid, log sample_overrun skipped=N,
 * and add those slots to the missed tracker (the first one was due at the
 * new next_due_ms, before the skip moves it on). */
static void advance_schedule(gt_light_loop *loop, uint64_t now_ms)
{
    loop->next_due_ms += GT_LIGHT_PERIOD_MS;
    if (now_ms < loop->next_due_ms) {
        return;
    }
    uint64_t skipped = (now_ms - loop->next_due_ms) / GT_LIGHT_PERIOD_MS + 1;
    gt_missed_add(&loop->missed, skipped > UINT32_MAX ? UINT32_MAX : (uint32_t)skipped,
                  loop->next_due_ms);
    loop->next_due_ms += skipped * GT_LIGHT_PERIOD_MS;
    char fields[32];
    snprintf(fields, sizeof fields, "skipped=%llu", (unsigned long long)skipped);
    log_event(loop, GT_LOG_WARN, "sample_overrun", fields);
}

/* Log the driver's read totals since open as `i2c_stats reads=N
 * first_fail=F failed=S` (DESIGN.md "I2C read failure rate"), so the soak
 * report can take first_fail / reads and failed / reads from the last line
 * a run logged. Nothing before the first read. */
static void log_i2c_stats(const gt_light_loop *loop)
{
    gt_i2c_read_counts counts;
    gt_light_read_counts(loop->ctx.sensor, &counts);
    if (counts.reads == 0) {
        return;
    }
    char fields[80];
    snprintf(fields, sizeof fields, "reads=%lu first_fail=%lu failed=%lu",
             (unsigned long)counts.reads, (unsigned long)counts.first_fail,
             (unsigned long)counts.failed);
    log_event(loop, GT_LOG_INFO, "i2c_stats", fields);
}

/* Log the jitter window's sample_stats line (none for a window with no
 * reads) and start the next window at now_ms; then the i2c_stats line, so
 * both come once per window and once at stop. */
static void log_stats_line(gt_light_loop *loop, uint64_t now_ms)
{
    char fields[96];
    if (gt_sample_stats_take_line(&loop->jitter, now_ms, fields, sizeof fields)) {
        log_event(loop, GT_LOG_INFO, "sample_stats", fields);
    }
    log_i2c_stats(loop);
}

/* log_stats_line, but only once the window has ended. */
static void log_stats_if_due(gt_light_loop *loop, uint64_t now_ms)
{
    if (gt_sample_stats_window_due(&loop->jitter, now_ms)) {
        log_stats_line(loop, now_ms);
    }
}

/* Log the partial window and send any pending GAP at stop (see light_loop.h). */
void gt_light_loop_finish(gt_light_loop *loop, uint64_t now_ms)
{
    if (loop == NULL) {
        return;
    }
    log_stats_line(loop, now_ms);
    /* Slots skipped since the last reading would otherwise die with the
     * process (the rest of loss path 1): send them as one GAP now. */
    gt_msg gap;
    if (gt_missed_take_gap(&loop->missed, GT_SENSOR_LIGHT, loop->counter, &gap)) {
        log_ipc_events(loop, hand_to_client(loop, &gap, now_ms));
    }
}

/* Run one tick (see light_loop.h). */
gt_status gt_light_loop_tick(gt_light_loop *loop, uint64_t now_ms, uint64_t now_us,
                             uint64_t *next_due_out)
{
    if (loop == NULL) {
        return GT_ERR_INVAL;
    }
    /* Close the window before this tick's read, so the read lands in the next one. */
    log_stats_if_due(loop, now_ms);
    /* Due ticks keep the schedule even while offline; should_read decides the read. */
    int due = now_ms >= loop->next_due_ms;
    uint32_t raw = 0;
    int have_value = 0;
    if (due && gt_health_should_read(&loop->health, now_ms)) {
        /* Lateness: how far past its due time this read starts, in µs. */
        gt_sample_stats_add(&loop->jitter, (int64_t)(now_us - loop->next_due_ms * 1000u));
        have_value = take_reading(loop, now_ms, &raw);
    }
    /* Sending drains the ring too; with nothing to send, pump so it still drains. */
    unsigned events = 0;
    if (have_value) {
        events = send_reading(loop, raw, now_ms);
    } else {
        if (due) {
            /* A due slot with no value (failed read, or offline with no
             * probe due) is a skipped slot: it goes out in the next GAP. */
            gt_missed_add(&loop->missed, 1, loop->next_due_ms);
        }
        gt_ipc_client_pump(loop->ctx.client, now_ms, &events);
    }
    log_ipc_events(loop, events);
    if (due) {
        advance_schedule(loop, now_ms);
    }
    if (next_due_out != NULL) {
        *next_due_out = loop->next_due_ms;
    }
    return GT_OK;
}
