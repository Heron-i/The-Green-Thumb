/* BH1750 ambient light sensor driver (see light_sensor.h).
 *
 * Purpose: speaks the BH1750 protocol over the gt_i2c_ops seam: power-on and
 * mode select at open, a 2-byte measurement read, and the read retry policy
 * from DESIGN.md's failure-mode table ("Retry 3x at 10 ms, then skip").
 * It makes no system calls itself; all bus traffic and waits go through
 * bus.ops, so tests can run every path against a fake bus.
 *
 * Device model: after POWER_ON + CONT_HRES the chip measures continuously
 * (high-res, 1 lx/count, <= 180 ms per conversion) and each 2-byte read
 * returns the latest result, high byte first. Lux = count / 1.2. The driver
 * returns the raw count; conversion happens downstream.
 *
 * Not here: offline/online tracking after repeated failures. That belongs to
 * the light_sensor process, which sees the run of consecutive errors. */
#include "light_sensor.h"
#include "i2c_device.h"

#include <stdlib.h>

/* The bus must stay the first member: gt_i2c_device_open/_reinit
 * (i2c_device.h) reach it through the start of the struct. */
struct gt_light_sensor {
    gt_i2c_bus         bus;
    gt_i2c_read_counts counts;   /* read totals since open (zeroed by calloc) */
};

/* Send a one-byte BH1750 opcode. */
static gt_status send_cmd(const gt_i2c_bus *bus, uint8_t op)
{
    return bus->ops->write(bus->ctx, &op, 1);
}

/* The init sequence: power on, reset the data register, start continuous
 * high-res mode, then wait one worst-case conversion so the next read
 * returns real data. Stops at the first NACKed command (GT_ERR_IO) without
 * waiting. Passed to gt_i2c_device_open and _reinit; closes nothing. */
static gt_status init_chip(const gt_i2c_bus *bus)
{
    if (send_cmd(bus, GT_BH1750_POWER_ON) != GT_OK ||
        send_cmd(bus, GT_BH1750_RESET) != GT_OK ||
        send_cmd(bus, GT_BH1750_CONT_HRES) != GT_OK) {
        return GT_ERR_IO;
    }
    bus->ops->sleep_ms(bus->ctx, GT_BH1750_MEAS_MAX_MS);
    return GT_OK;
}

/* Open the BH1750 on the Linux bus `i2c_dev` at GT_LIGHT_I2C_ADDR.
 * Returns NULL if the bus cannot be opened or the device does not respond. */
gt_light_sensor *gt_light_open(const char *i2c_dev)
{
    gt_i2c_bus bus;
    if (gt_i2c_linux_open(i2c_dev, GT_LIGHT_I2C_ADDR, &bus) != GT_OK) {
        return NULL;
    }
    return gt_light_open_bus(bus);
}

/* Initialise the device on an already-open bus (init_chip), so the first
 * read returns real data. The power-on write is the first point where a
 * missing device shows up (no ACK -> GT_ERR_IO).
 * Takes ownership of `bus`: on any failure the bus is closed and NULL is
 * returned, so the caller never has to clean up (gt_i2c_device_open). */
gt_light_sensor *gt_light_open_bus(gt_i2c_bus bus)
{
    return gt_i2c_device_open(bus, sizeof(gt_light_sensor), init_chip);
}

/* Re-run init_chip on an open sensor (see light_sensor.h). The bus stays
 * open on failure: the sensor is still the caller's to probe or close. */
gt_status gt_light_reinit(gt_light_sensor *s)
{
    return gt_i2c_device_reinit(s, init_chip);
}

/* One read with its retries, shared by the counted and uncounted reads.
 * A failed attempt is retried up to GT_LIGHT_RETRIES times,
 * GT_LIGHT_RETRY_GAP_MS apart; if every attempt fails, returns GT_ERR_IO
 * and leaves `raw_out` untouched. Sets *first_attempt_failed (an int used
 * as a yes/no flag: 1 or 0, passed by pointer so it can be reported back
 * like raw_out) to whether the first bus transaction failed. Arguments are
 * already checked. */
static gt_status read_with_retries(gt_light_sensor *s, uint32_t *raw_out,
                                   int *first_attempt_failed)
{
    uint8_t b[2];
    *first_attempt_failed = 0;
    /* Invariant: every earlier attempt failed and raw_out is untouched. */
    for (int attempt = 0; attempt <= GT_LIGHT_RETRIES; attempt++) {
        if (attempt > 0) {
            s->bus.ops->sleep_ms(s->bus.ctx, GT_LIGHT_RETRY_GAP_MS);
        }
        if (s->bus.ops->read(s->bus.ctx, b, sizeof b) == GT_OK) {
            *raw_out = ((uint32_t)b[0] << 8) | b[1];
            return GT_OK;
        }
        if (attempt == 0) {
            *first_attempt_failed = 1;
        }
    }
    return GT_ERR_IO;
}

/* Read the latest measurement as a raw 16-bit count into `raw_out`, and
 * count it: one read in the totals however many retries it takes, plus
 * first_fail if its first attempt failed and failed if every attempt did.
 * On GT_ERR_IO `raw_out` is untouched so the caller can skip the sample.
 * GT_ERR_INVAL on NULL args (not counted: no read was attempted). */
gt_status gt_light_read(gt_light_sensor *s, uint32_t *raw_out)
{
    if (s == NULL || raw_out == NULL) {
        return GT_ERR_INVAL;
    }
    int first_attempt_failed = 0;
    s->counts.reads++;
    gt_status status = read_with_retries(s, raw_out, &first_attempt_failed);
    if (first_attempt_failed) {
        s->counts.first_fail++;
    }
    if (status != GT_OK) {
        s->counts.failed++;
    }
    return status;
}

/* The same read without touching the totals (see light_sensor.h). */
gt_status gt_light_read_uncounted(gt_light_sensor *s, uint32_t *raw_out)
{
    if (s == NULL || raw_out == NULL) {
        return GT_ERR_INVAL;
    }
    int first_attempt_failed = 0;
    return read_with_retries(s, raw_out, &first_attempt_failed);
}

/* Copy the read totals into *counts_out; all zero for a NULL sensor.
 * Nothing for a NULL counts_out. */
void gt_light_read_counts(const gt_light_sensor *s, gt_i2c_read_counts *counts_out)
{
    if (counts_out == NULL) {
        return;
    }
    const gt_i2c_read_counts zero = { 0 };
    *counts_out = s != NULL ? s->counts : zero;
}

/* Power the device down (best effort: an unplugged sensor must still close
 * cleanly), then release the bus and the driver state. NULL-safe. */
void gt_light_close(gt_light_sensor *s)
{
    if (s == NULL) {
        return;
    }
    (void)send_cmd(&s->bus, GT_BH1750_POWER_DOWN);
    s->bus.ops->close(s->bus.ctx);
    free(s);
}
