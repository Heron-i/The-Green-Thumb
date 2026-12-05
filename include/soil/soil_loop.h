#ifndef SOIL_LOOP_H
#define SOIL_LOOP_H

#include <stdint.h>
#include "gt_log.h"
#include "i2c_bus.h"
#include "ipc.h"

/* The soil_sensor process's work, minus the process: open the seesaw,
 * read it on a fixed schedule, send each reading to the hub, and handle
 * the DESIGN.md failure-mode rows for a sensor (read errors, offline and
 * online, re-init after a replug, open failing at startup, overruns).
 *
 * Pure logic, so it runs in tests with no Pi and no hub: the caller passes
 * a monotonic time in ms to every tick, and the loop reaches the outside
 * only through three seams. The bus opener gives it an I2C bus (the real
 * one, or a fake_i2c), the IPC client sends to the hub (the real socket,
 * or a fake_sock), and the log callback receives each event (main formats
 * and prints it; tests capture it). src/soil/soil_sensor_main.c is the thin
 * process around it. */

#define GT_SOIL_PERIOD_MS 60000u   /* DESIGN.md: 1 soil reading per 60 s */
/* One sample_stats line per 60 min (SoakTargets.md C2): 60 reads at the
 * real period, so a window's nearest-rank p99 equals its max; the soak
 * report pools the windows for the run's p99. */
#define GT_SOIL_STATS_WINDOW_MS 3600000u

/* Open an I2C bus to the seesaw's address. The real one is
 * gt_i2c_linux_open(dev, GT_SOIL_I2C_ADDR, bus_out). GT_OK or GT_ERR_IO.
 * `typedef ... (*name)(...)` names a function-pointer type: a variable of
 * this type holds the address of a function with this signature, so the
 * loop can call whichever function the caller chose. */
typedef gt_status (*gt_soil_bus_open_fn)(void *ctx, gt_i2c_bus *bus_out);

/* Receive one log event. `event` is a DESIGN.md name (e.g. "sensor_offline");
 * `fields` is "key=value ..." or "" (never NULL). Both point at memory the
 * loop owns, valid only during the call. */
typedef void (*gt_soil_log_fn)(void *ctx, gt_log_level level, const char *event,
                               const char *fields);

typedef struct {
    uint32_t            period_ms;   /* GT_SOIL_PERIOD_MS in production; > 0 */
    gt_soil_bus_open_fn bus_open;
    void               *bus_ctx;
    gt_soil_log_fn      log;
    void               *log_ctx;
} gt_soil_loop_cfg;

typedef struct gt_soil_loop gt_soil_loop;

/* Create a loop whose first reading is due at `now_ms`. Does no I/O: the
 * first tick opens the sensor. Takes ownership of `client` (closed by
 * gt_soil_loop_destroy, or here on failure). NULL if cfg or client is
 * NULL, period_ms is 0, bus_open or log is NULL, or there's no memory. */
gt_soil_loop *gt_soil_loop_create(const gt_soil_loop_cfg *cfg, gt_ipc_client *client,
                                  uint64_t now_ms);
/* One pass, meant to be called every ~100 ms. In order:
 *   - sensor not open: try to open it (at once, then every 5 s);
 *   - offline: probe with gt_soil_reinit every 5 s;
 *   - a reading due: read it and send it as {DATA, SOIL, counter,
 *     read_ms, raw}, behind one GAP for any slots skipped since the last
 *     reading (failed read, offline, not open, overrun; PF-24);
 *   - pump the client, so buffered readings drain even with no new one.
 * GT_OK, or GT_ERR_INVAL for NULL. Failures are logged, never returned:
 * the process keeps running.
 *
 * Jitter (SoakTargets.md C2): each scheduled read adds its lateness (now_us
 * minus the slot's due time, in µs) to a GT_SOIL_STATS_WINDOW_MS window.
 * The first tick at or past the window's end logs `sample_stats samples=N
 * p50_us= p99_us= max_us=` for it, then starts the next. Offline probes
 * run off the schedule and add nothing.
 *
 * gt_soil_loop_tick_us is the full form: now_us is the same moment as
 * now_ms in µs (the caller reads the clock once and passes now_us / 1000
 * as now_ms); only the jitter window uses it. gt_soil_loop_tick(loop,
 * now_ms) is the same call with now_us = now_ms * 1000, for callers that
 * don't measure jitter. */
gt_status     gt_soil_loop_tick_us(gt_soil_loop *loop, uint64_t now_ms, uint64_t now_us);
gt_status     gt_soil_loop_tick(gt_soil_loop *loop, uint64_t now_ms);
/* The same tick, with now_us: the same moment in µs (the caller reads the
 * clock once and passes now_us / 1000 as now_ms). Only the jitter window
 * uses it: every scheduled read (good or failed) adds its lateness,
 * now_us minus the slot's due time, and the first tick at or past the
 * window's end logs `sample_stats samples=N p50_us= p99_us= max_us=` for
 * the window before it. Offline probes and slots with the sensor not open
 * add nothing (they aren't reads on the schedule). gt_soil_loop_tick is
 * this with now_us = now_ms * 1000. GT_OK, or GT_ERR_INVAL for NULL. */
gt_status     gt_soil_loop_tick_us(gt_soil_loop *loop, uint64_t now_ms, uint64_t now_us);
/* At stop, before soil_stop: log the open jitter window's sample_stats
 * line (nothing for an empty window; the window restarts at now_ms, so a
 * second call logs nothing). Then, if slots were skipped since the last
 * reading (a stop while offline), send them as one GAP and move the
 * counter past them, so soil_stop counter= still equals DATA + GAP
 * readings (PF-24). A second call sends nothing. NULL is a no-op. */
void          gt_soil_loop_finish(gt_soil_loop *loop, uint64_t now_ms);
/* The counter the next reading will carry: how many slots have been
 * handed to the client so far, as DATA readings (sent or refused) or
 * inside GAPs. A skipped slot moves it only once its GAP is sent, with the
 * next reading. soil_stop logs it as counter=N, which then equals DATA +
 * GAP readings in the log. 0 for NULL. */
uint32_t      gt_soil_loop_counter(const gt_soil_loop *loop);
/* Monotonic ms when the next scheduled reading is due: always the create
 * time + k * period, however late or off-slot the ticks came. The main
 * sleeps until the earlier of this and its next 100 ms tick, so a read is
 * never late by the tick's offset after a slow tick. 0 for NULL. */
uint64_t      gt_soil_loop_next_due_ms(const gt_soil_loop *loop);
/* Close the sensor (if open) and the client, and free the loop. NULL-safe. */
void          gt_soil_loop_destroy(gt_soil_loop *loop);

#endif
