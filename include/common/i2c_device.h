#ifndef I2C_DEVICE_H
#define I2C_DEVICE_H

#include <stddef.h>
#include "i2c_bus.h"

/* Shared open and re-init for I2C sensor drivers (soil, light).
 *
 * Every driver keeps its state in a struct whose FIRST member is its
 * gt_i2c_bus. C guarantees a pointer to a struct can be used as a pointer
 * to its first member, so these helpers can reach the bus without knowing
 * the driver's own type. */

/* Running read totals one driver keeps from open to close (DESIGN.md
 * Evaluation plan, "I2C read failure rate": report the first-attempt
 * failure rate, and < 0.1% of samples skipped after 3 retries). They count
 * attempted reads of the initialized sensor that are meant to produce a
 * sample, not bus transactions: a read and its retries are one read, and
 * a read that only checks the chip answers (light's offline probe,
 * gt_light_read_uncounted) is not counted.
 *   reads       attempted sample reads (the driver's counted read)
 *   first_fail  reads whose first attempt failed (recovered by a retry
 *               or not), so first-attempt failure rate = first_fail / reads
 *   failed      reads where every attempt failed: a sample lost to I2C
 *               errors. Slots skipped while offline are never read, so
 *               the skip rate comes from the log's GAP readings instead
 * uint32_t at 1 read/s lasts over 100 years before it wraps. */
typedef struct {
    uint32_t reads;
    uint32_t first_fail;
    uint32_t failed;
} gt_i2c_read_counts;

/* A function pointer type: holds the address of a driver's init_chip,
 * which runs that chip's start-up sequence on `bus`. GT_OK when the chip
 * answered as expected, GT_ERR_IO otherwise. */
typedef gt_status (*gt_i2c_init_fn)(const gt_i2c_bus *bus);

/* Allocate state_size bytes of driver state, store `bus` as its first
 * member, and run init_chip on it. Takes ownership of `bus`: on any failure
 * (NULL ops, state_size too small for the bus, out of memory, init failed)
 * the bus is closed if it has ops, and NULL is returned, so the caller
 * never has to clean up. void * is C's "pointer to any type"; the driver's
 * return converts it to its own sensor type. */
void *gt_i2c_device_open(gt_i2c_bus bus, size_t state_size, gt_i2c_init_fn init_chip);

/* Re-run init_chip on the bus at the start of `state` (an open driver's
 * state). Returns init_chip's result; the bus stays open on failure, so the
 * sensor is still the caller's to probe or close. GT_ERR_INVAL on NULL
 * state. */
gt_status gt_i2c_device_reinit(void *state, gt_i2c_init_fn init_chip);

#endif
