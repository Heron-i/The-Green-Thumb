#ifndef GT_CLOCK_H
#define GT_CLOCK_H

/* gt_clock: the three clock reads every process needs, in one place
 * instead of a private copy per file.
 *
 * Wall time (CLOCK_REALTIME) is the time of day: it stamps records and
 * names segments, and it can jump when NTP sets the clock. Monotonic time
 * (CLOCK_MONOTONIC) only ever moves forward, so it is the one to use for
 * durations and deadlines. */
#include <stdint.h>

/* Wall-clock time in microseconds since 1970-01-01 UTC. */
uint64_t gt_wall_us(void);

/* Monotonic time in microseconds (never jumps when the wall clock is set). */
uint64_t gt_monotonic_us(void);

/* Monotonic time in milliseconds: the same clock as gt_monotonic_us. */
uint64_t gt_monotonic_ms(void);

#endif
