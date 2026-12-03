/* gt_clock: shared wall and monotonic clock reads (see gt_clock.h). */
#include <time.h>

#include "gt_clock.h"

/* Read one clock and convert seconds + nanoseconds to microseconds. */
static uint64_t read_clock_us(clockid_t clock_id)
{
    struct timespec now;
    clock_gettime(clock_id, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

uint64_t gt_wall_us(void)
{
    return read_clock_us(CLOCK_REALTIME);
}

uint64_t gt_monotonic_us(void)
{
    return read_clock_us(CLOCK_MONOTONIC);
}

uint64_t gt_monotonic_ms(void)
{
    return read_clock_us(CLOCK_MONOTONIC) / 1000u;
}
