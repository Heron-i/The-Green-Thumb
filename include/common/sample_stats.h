#ifndef SAMPLE_STATS_H
#define SAMPLE_STATS_H

#include <stddef.h>
#include <stdint.h>

/* Sampling-jitter window for one sensor process (SoakTargets.md L2 / C2;
 * DESIGN.md Evaluation plan, "Sampling jitter": p99 < 10 ms).
 *
 * Each due read adds its lateness: how many µs after its scheduled time the
 * read happened. When the window's time is up (10 min for light, 60 min
 * for soil), the process takes one `sample_stats` log line with the
 * window's p50 / p99 / max lateness and the window starts over. At stop it
 * takes the partial window the same way, so no samples go unreported.
 *
 * Pure logic, like missed_slots.h: no clock, no logging. The caller passes
 * the times in and writes the line. Used by the light and soil processes,
 * so it lives in common/. */

/* Most samples one window stores: 10 min of light at 1 Hz. Soil's 60 min
 * window at 1 per 60 s needs only 60. A fixed size keeps the struct free of
 * malloc and VLAs. */
#define GT_SAMPLE_STATS_CAPACITY 600

typedef struct {
    int64_t  lateness_us[GT_SAMPLE_STATS_CAPACITY]; /* this window's samples, in
                                                     * the order they came;
                                                     * int64_t: a signed 64-bit
                                                     * integer */
    uint32_t count;            /* samples stored, at most the capacity */
    uint32_t overflow;         /* samples that came after the array was full:
                                * counted and kept in max_us, not stored */
    int64_t  max_us;           /* largest lateness this window, stored or not */
    uint64_t window_start_ms;  /* monotonic ms the window began */
    uint64_t window_ms;        /* how long a window lasts */
} gt_sample_stats;

/* Start an empty window of window_ms that begins at now_ms. NULL is a
 * no-op. */
void gt_sample_stats_init(gt_sample_stats *stats, uint64_t window_ms, uint64_t now_ms);

/* Add one read's lateness in µs. Once the array is full, the sample only
 * raises overflow and max_us. NULL is a no-op. */
void gt_sample_stats_add(gt_sample_stats *stats, int64_t lateness_us);

/* 1 if now_ms is at or past the window's end (window_start_ms + window_ms),
 * else 0. 0 for NULL. */
int  gt_sample_stats_window_due(const gt_sample_stats *stats, uint64_t now_ms);

/* Write the window's fields into buf:
 *   "samples=N p50_us=A p99_us=B max_us=C"
 * where N counts every sample (stored + overflow), p50 / p99 are taken
 * from the stored samples (the nearest-rank rule light_probe uses), and
 * max_us covers them all. Then start a new, empty window at now_ms.
 * Returns 1 if a line was written. Returns 0 and writes nothing when the
 * window had no samples (the window still restarts at now_ms), or when an
 * argument is NULL or size is 0 (the window is left as it was). Sorts the
 * stored samples in place. */
int  gt_sample_stats_take_line(gt_sample_stats *stats, uint64_t now_ms, char *buf, size_t size);

#endif
