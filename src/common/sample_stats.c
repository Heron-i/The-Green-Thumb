/* The sampling-jitter window (see sample_stats.h).
 *
 * Purpose: collect each due read's lateness over one window and turn it
 * into the `sample_stats` log line the soak reads jitter p99 from
 * (SoakTargets.md L2 / C2). Pure logic: no clock, no logging; the sensor
 * process passes the times in and writes the line. */
#include "sample_stats.h"

#include <stdio.h>
#include <stdlib.h>

/* qsort's comparator for int64_t, ascending. Compares instead of
 * subtracting, so two far-apart values can't overflow the result. */
static int compare_lateness(const void *left, const void *right)
{
    int64_t left_value = *(const int64_t *)left;
    int64_t right_value = *(const int64_t *)right;
    return (left_value > right_value) - (left_value < right_value);
}

/* The pct-th percentile of `count` ascending samples by the nearest-rank
 * rule: the ceil(pct/100 * count)-th smallest. The same rule as
 * gt_probe_percentile in sensor_probe.c, copied so the sensor processes
 * don't link the probe. count must be > 0. */
static int64_t nearest_rank(const int64_t *sorted, uint32_t count, uint32_t pct)
{
    uint32_t rank = (pct * count + 99) / 100;
    return sorted[rank > 0 ? rank - 1 : 0];
}

/* Start an empty window (see sample_stats.h). */
void gt_sample_stats_init(gt_sample_stats *stats, uint64_t window_ms, uint64_t now_ms)
{
    if (stats == NULL) {
        return;
    }
    stats->count = 0;
    stats->overflow = 0;
    stats->max_us = 0;
    stats->window_start_ms = now_ms;
    stats->window_ms = window_ms;
}

/* Add one read's lateness (see sample_stats.h). Every sample can raise
 * max_us; only the first GT_SAMPLE_STATS_CAPACITY are stored. */
void gt_sample_stats_add(gt_sample_stats *stats, int64_t lateness_us)
{
    if (stats == NULL) {
        return;
    }
    if (lateness_us > stats->max_us) {
        stats->max_us = lateness_us;
    }
    if (stats->count < GT_SAMPLE_STATS_CAPACITY) {
        stats->lateness_us[stats->count] = lateness_us;
        stats->count++;
    } else {
        stats->overflow++;
    }
}

/* 1 once now_ms reaches the window's end (see sample_stats.h). */
int gt_sample_stats_window_due(const gt_sample_stats *stats, uint64_t now_ms)
{
    if (stats == NULL) {
        return 0;
    }
    return now_ms >= stats->window_start_ms + stats->window_ms;
}

/* Write the window's line and start the next window (see sample_stats.h).
 * Bad arguments leave the window as it was, so its samples are not lost. */
int gt_sample_stats_take_line(gt_sample_stats *stats, uint64_t now_ms, char *buf, size_t size)
{
    if (stats == NULL || buf == NULL || size == 0) {
        return 0;
    }
    int wrote_line = 0;
    if (stats->count > 0) {
        qsort(stats->lateness_us, stats->count, sizeof stats->lateness_us[0], compare_lateness);
        snprintf(buf, size, "samples=%lu p50_us=%lld p99_us=%lld max_us=%lld",
                 (unsigned long)stats->count + stats->overflow,
                 (long long)nearest_rank(stats->lateness_us, stats->count, 50),
                 (long long)nearest_rank(stats->lateness_us, stats->count, 99),
                 (long long)stats->max_us);
        wrote_line = 1;
    }
    gt_sample_stats_init(stats, stats->window_ms, now_ms);
    return wrote_line;
}
