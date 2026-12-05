/* light_probe: on-Pi bring-up check for the BH1750 light sensor.
 *
 * Purpose: the unit tests prove the driver against a fake bus; this program
 * proves the real hardware path, which no test on a dev machine can reach.
 * It runs the same driver code the light_sensor process will use and prints
 * a PASS/FAIL checklist, exiting nonzero if any check fails:
 *   1. the I2C bus device opens        (I2C enabled, permissions OK)
 *   2. a BH1750 ACKs at 0x23           (wiring, ADDR pin, power)
 *   3. one measurement reads           (basic C read, raw count + lux)
 *   4. N samples on a fixed period     (sampling interval and jitter)
 * The checklist itself is shared with soil_probe (sensor_probe.c); this
 * file only describes the BH1750.
 *
 * Usage: light_probe [-d /dev/i2c-1] [-n samples] [-p period_ms]
 * Wiring (Pi header): VCC -> 3.3V pin 1, GND -> pin 6, SDA -> GPIO2 pin 3,
 * SCL -> GPIO3 pin 5, ADDR -> GND or unconnected (0x23; 3.3V gives 0x5C). */
#include "light_sensor.h"
#include "sensor_probe.h"

/* Adapters: the shared runner holds the sensor as void *, so each driver
 * call is wrapped to convert it back to a gt_light_sensor *. */
static void *open_light(gt_i2c_bus bus)
{
    return gt_light_open_bus(bus);
}

static gt_status read_light(void *sensor, uint32_t *raw_out)
{
    return gt_light_read(sensor, raw_out);
}

static void close_light(void *sensor)
{
    gt_light_close(sensor);
}

/* The period must outlast one high-res conversion, or reads would return
 * the same measurement twice. */
static const gt_probe_sensor LIGHT_PROBE = {
    .i2c_addr        = GT_LIGHT_I2C_ADDR,
    .default_samples = 60,
    .min_period_ms   = GT_BH1750_MEAS_MAX_MS,
    .retries         = GT_LIGHT_RETRIES,
    .device_label    = "BH1750 answers at 0x23",
    .device_hint     = "      hint: run `i2cdetect -y 1`; expect 23. Nothing shown -> check wiring/power;\n"
                       "            5c shown -> ADDR pin is high, tie it to GND\n",
    .read_fail_note  = "",
    .raw_note        = "",
    .sampling_prompt = "cover the sensor / shine a light to see lux follow",
    .stuck_hint      = "vary the light",
    .converted_name  = "lux",
    .convert_raw     = gt_light_raw_to_lux,
    .cv_limit_pct    = 2.0,   /* DESIGN.md repeatability: CV < 2% */
    .ref_tol_pct     = 20.0,  /* DESIGN.md light accuracy: within +/-20% of the meter */
    .open_bus        = open_light,
    .read            = read_light,
    .close           = close_light,
};

int main(int argc, char **argv)
{
    return gt_probe_run(argc, argv, &LIGHT_PROBE);
}
