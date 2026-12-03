#ifndef SUPERVISOR_NOTIFY_H
#define SUPERVISOR_NOTIFY_H

/* supervisor_notify: what the supervisor's loop tells systemd, and when
 * (Mechanism E, step E9).
 *
 * sd_notify.h knows how to send a message; this decides which message the
 * supervisor's state calls for: READY=1 once every child has started,
 * STOPPING=1 once shutdown begins, and WATCHDOG=1 about once a second. If
 * the loop hangs the pings stop, and systemd (WatchdogSec=10) restarts the
 * service. Started by hand the notifier is off and nothing is sent. */
#include <stdint.h>

#include "sd_notify.h"
#include "supervisor.h"

/* How often systemd's watchdog is pinged. The unit's WatchdogSec=10
 * allows ten times this before systemd steps in. */
#define GT_SUP_WATCHDOG_PING_MS 1000

/* The link to systemd and what has gone over it. Start the three tracking
 * fields at 0; last_ping_ms = 0 means the first call pings at once. */
typedef struct {
    gt_sd_notify notifier;       /* from gt_sd_notify_open */
    int          ready_sent;     /* READY=1 has gone out */
    int          stopping_sent;  /* STOPPING=1 has gone out */
    uint64_t     last_ping_ms;   /* when WATCHDOG=1 last went out (monotonic ms) */
} gt_sup_systemd_link;

/* Call once per loop pass. Sends READY=1 the first time every registered
 * child has started at least once, STOPPING=1 the first time the
 * supervisor is shutting down, and WATCHDOG=1 if GT_SUP_WATCHDOG_PING_MS
 * have passed since the last. A failed send is ignored: systemd, if it is
 * there, notices the missing pings on its own. */
void gt_sup_tell_systemd(gt_sup_systemd_link *link, const gt_supervisor *supervisor,
                         uint64_t now_ms);

#endif
