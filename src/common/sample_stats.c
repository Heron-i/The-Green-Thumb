/* The sampling-jitter window (see sample_stats.h).
 *
 * Purpose: collect each due read's lateness over one window and turn it
 * into the `sample_stats` log line the soak reads jitter p99 from
 * (SoakTargets.md L2 / C2). Pure logic: no clock, no logging; the sensor
 * process passes the times in and writes the line. */
#include "sample_stats.h"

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
