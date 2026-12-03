/* storage_clock_wait: storage_main's heartbeat and clock wait (see
 * storage_clock_wait.h). */
#define _DEFAULT_SOURCE   /* adjtimex() in <sys/timex.h> is a Linux extension */

#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef __linux__
#include <sys/timex.h>
#endif

#include "gt_clock.h"
#include "storage_clock_wait.h"

/* Send one line through the heartbeat's log callback, if it has one. */
static void heartbeat_log(const gt_storage_heartbeat *heartbeat, gt_log_level level,
                          const char *event, const char *fields)
{
    if (heartbeat->log != NULL) {
        heartbeat->log(heartbeat->log_ctx, level, event, fields);
    }
}

/* Log what gt_hb_client_tick reported (heartbeat.h): a failed spell once,
 * with its errno, and the first good beat after it. */
static void log_heartbeat_events(unsigned events, const gt_storage_heartbeat *heartbeat)
{
    if (events & GT_HB_EV_SEND_ERROR) {
        char fields[32];
        snprintf(fields, sizeof fields, "errno=%d", heartbeat->client.last_errno);
        heartbeat_log(heartbeat, GT_LOG_WARN, "heartbeat_send_error", fields);
    }
    if (events & GT_HB_EV_RECONNECT) {
        heartbeat_log(heartbeat, GT_LOG_INFO, "heartbeat_reconnect", NULL);
    }
}

void gt_storage_beat_values(const gt_storage *storage, uint64_t now_ms,
                            uint32_t *progress_out, uint32_t *stall_ms_out)
{
    uint32_t progress = 0;
    uint32_t stall_ms = 0;
    gt_storage_stats stats;
    if (storage != NULL && gt_storage_read_stats(storage, &stats) == GT_OK) {
        progress = (uint32_t)stats.committed_records;   /* low 32 bits: logs only */
        if (stats.last_flush_pass_ms != 0 && now_ms > stats.last_flush_pass_ms) {
            uint64_t stalled_for_ms = now_ms - stats.last_flush_pass_ms;
            stall_ms = stalled_for_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)stalled_for_ms;
        }
    }
    *progress_out = progress;
    *stall_ms_out = stall_ms;
}

void gt_storage_beat_on_pass(void *pass_ctx, uint64_t now_ms)
{
    gt_storage_heartbeat *heartbeat = pass_ctx;
    uint32_t progress = 0;
    uint32_t stall_ms = 0;
    gt_storage_beat_values(heartbeat->storage, now_ms, &progress, &stall_ms);
    unsigned events = gt_hb_client_tick(&heartbeat->client, now_ms, progress, stall_ms);
    log_heartbeat_events(events, heartbeat);
}

int gt_storage_clock_plausible(uint64_t wall_s)
{
    return wall_s >= GT_EARLIEST_VALID_S;
}

/* adjtimex returns TIME_ERROR while NTP hasn't synced the clock. It is
 * Linux only; elsewhere only the date check is made. */
int gt_storage_clock_synced(void)
{
    if (!gt_storage_clock_plausible(gt_wall_us() / 1000000u)) {
        return 0;
    }
#ifdef __linux__
    struct timex clock_state;   /* the kernel's clock and NTP state */
    memset(&clock_state, 0, sizeof clock_state);   /* modes = 0: only read */
    int state = adjtimex(&clock_state);
    if (state == -1 || state == TIME_ERROR) {
        return 0;
    }
#endif
    return 1;
}

/* Signals are not installed yet when this runs, so a SIGTERM here simply
 * ends the process. The hub's 1024-record queue (about 17 min at 1 Hz)
 * holds readings meanwhile. */
void gt_storage_wait_for_clock(const char *log_dir, gt_storage_heartbeat *heartbeat)
{
    int empty = 0;
    if (gt_storage_log_empty(log_dir, &empty) != GT_OK || !empty || gt_storage_clock_synced()) {
        return;
    }
    char fields[48];
    snprintf(fields, sizeof fields, "max_s=%d", GT_CLOCK_WAIT_MAX_S);
    heartbeat_log(heartbeat, GT_LOG_WARN, "clock_wait", fields);
    const struct timespec one_second = { 1, 0 };
    int waited_s = 0;
    /* invariant: the clock was unsynced at every one of the waited_s checks */
    while (waited_s < GT_CLOCK_WAIT_MAX_S && !gt_storage_clock_synced()) {
        nanosleep(&one_second, NULL);
        waited_s++;
        gt_storage_beat_on_pass(heartbeat, gt_monotonic_ms());
    }
    int synced = gt_storage_clock_synced();
    snprintf(fields, sizeof fields, "waited_s=%d synced=%d", waited_s, synced);
    heartbeat_log(heartbeat, synced ? GT_LOG_INFO : GT_LOG_WARN, "clock_wait_done", fields);
}
