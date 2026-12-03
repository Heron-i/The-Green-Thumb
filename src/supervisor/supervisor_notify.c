/* supervisor_notify: what the supervisor's loop tells systemd, and when
 * (see supervisor_notify.h).
 *
 * Purpose: turn the supervisor's state into systemd's READY / STOPPING /
 * WATCHDOG messages, kept apart from sd_notify.c (which only sends them
 * and knows nothing about the supervisor) and from supervisor_main.c (so
 * the timing can be tested with a fake supervisor and a passed-in clock). */
#include "supervisor_notify.h"

/* 1 once every registered child has been started at least once: the
 * moment to tell systemd READY=1. A child left out (-x) has no argv, so it
 * doesn't count. */
static int all_children_started(const gt_supervisor *supervisor)
{
    /* Invariant: every registered child before child_id has started. */
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        const gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv != NULL && !child->ever_started) {
            return 0;
        }
    }
    return 1;
}

/* Each message is checked separately, so one call can send more than one. */
void gt_sup_tell_systemd(gt_sup_systemd_link *link, const gt_supervisor *supervisor,
                         uint64_t now_ms)
{
    if (!link->ready_sent && all_children_started(supervisor)) {
        gt_sd_notify_send(&link->notifier, "READY=1");
        link->ready_sent = 1;
    }
    if (!link->stopping_sent && supervisor->shutting_down) {
        gt_sd_notify_send(&link->notifier, "STOPPING=1");
        link->stopping_sent = 1;
    }
    if (now_ms - link->last_ping_ms >= GT_SUP_WATCHDOG_PING_MS) {
        gt_sd_notify_send(&link->notifier, "WATCHDOG=1");
        link->last_ping_ms = now_ms;
    }
}
