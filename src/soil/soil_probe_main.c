/* soil_probe: on-Pi bring-up check for the STEMMA seesaw soil sensor.
 *
 * Purpose: the unit tests prove the driver against a fake bus; this program
 * proves the real hardware path, which no test on a dev machine can reach.
 * It runs the same driver code the soil_sensor process will use and prints
 * a PASS/FAIL checklist, exiting nonzero if any check fails:
 *   1. the I2C bus device opens              (I2C enabled, permissions OK)
 *   2. a seesaw answers at 0x36 with ID 0x55 (wiring, power, right chip)
 *   3. one moisture read                     (raw count)
 *   4. N samples on a fixed period           (sampling interval and jitter)
 * The checklist itself is shared with light_probe (sensor_probe.c); this
 * file only describes the seesaw.
 *
 * The real soil period is 60 s; the default here is 1 s so bring-up is
 * quick and you can watch the count move (grip the probe, dip it in water).
 *
 * Usage: soil_probe [-d /dev/i2c-1] [-n samples] [-p period_ms]
 * Wiring (Pi header, shares the bus with the BH1750 at 0x23): VIN -> 3.3V
 * pin 1, GND -> pin 6, SDA -> GPIO2 pin 3, SCL -> GPIO3 pin 5. */
#include "soil_sensor.h"
#include "sensor_probe.h"

/* Shortest period accepted: comfortably above a worst-case read
 * (4 x 5 ms conversion + 3 x 10 ms retry gaps = 50 ms). */
#define SOIL_PROBE_MIN_PERIOD_MS 100

/* Adapters: the shared runner holds the sensor as void *, so each driver
 * call is wrapped to convert it back to a gt_soil_sensor *. */
static void *open_soil(gt_i2c_bus bus)
{
    return gt_soil_open_bus(bus);
}

static gt_status read_soil(void *sensor, uint32_t *raw_out)
{
    return gt_soil_read(sensor, raw_out);
}

static void close_soil(void *sensor)
{
    gt_soil_close(sensor);
}

/* Moisture is shown as the raw count only (calibration happens downstream),
 * so there is no converted column. */
static const gt_probe_sensor SOIL_PROBE = {
    .i2c_addr        = GT_SOIL_I2C_ADDR,
    .default_samples = 30,
    .min_period_ms   = SOIL_PROBE_MIN_PERIOD_MS,
    .retries         = GT_SOIL_RETRIES,
    .device_label    = "seesaw answers at 0x36 (ID 0x55)",
    .device_hint     = "      hint: run `i2cdetect -y 1`; expect 36. Nothing shown -> check wiring/power;\n"
                       "            36 shown -> it answered but the ID was not 0x55 (another chip?)\n",
    .read_fail_note  = " (I/O error or 0xFFFF)",
    .raw_note        = "  (roughly 200 dry/air .. 2000 wet)",
    .sampling_prompt = "grip the probe / dip it in water to see raw follow",
    .stuck_hint      = "grip the probe",
    .converted_name  = NULL,
    .convert_raw     = NULL,
    .cv_limit_pct    = 5.0,   /* DESIGN.md repeatability: CV < 5% */
    .ref_tol_pct     = 0.0,   /* no reference meter for soil: -r is refused */
    .open_bus        = open_soil,
    .read            = read_soil,
    .close           = close_soil,
};

int main(int argc, char **argv)
{
    return gt_probe_run(argc, argv, &SOIL_PROBE);
}
