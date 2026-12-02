#ifndef SD_NOTIFY_H
#define SD_NOTIFY_H

#include <stdint.h>
#include "ipc.h"

/* Telling systemd how the supervisor is doing (Mechanism E, step E9).
 *
 * Under systemd (tools/green-thumb.service, Type=notify, WatchdogSec=10)
 * the supervisor sends short text messages to the socket systemd names in
 * the NOTIFY_SOCKET environment variable: "READY=1" once its children are
 * started, "WATCHDOG=1" about once a second while its loop runs, and
 * "STOPPING=1" when shutdown begins. If the pings stop (the loop hung),
 * systemd kills and restarts the whole service (DESIGN.md Supervisor row
 * "Supervisor itself crashes or hangs").
 *
 * This is systemd's sd_notify protocol written out by hand, so no
 * libsystemd is needed: each message is one datagram on an AF_UNIX
 * SOCK_DGRAM socket, sent without waiting, like a heartbeat. Started by
 * hand there is no NOTIFY_SOCKET, and every call does nothing. */

/* The environment variable systemd sets for a Type=notify service. */
#define GT_SD_NOTIFY_ENV "NOTIFY_SOCKET"

/* Room for the socket address, including its ending '\0' (sun_path). */
#define GT_SD_NOTIFY_PATH_MAX 108

typedef struct {
    int    socket_fd;                          /* -1 = off: send does nothing */
    char   address[GT_SD_NOTIFY_PATH_MAX];     /* as given, '@' kept */
    int    abstract;                           /* 1 if the address began with '@' */
} gt_sd_notify;

/* Set up the notifier for notify_socket (normally getenv(GT_SD_NOTIFY_ENV)).
 *   NULL or "": GT_OK, off (not started by systemd).
 *   "@name" is an abstract socket: a name with no file, which the kernel
 *   writes with a leading '\0' instead of the '@'. Anything else is a path.
 *   GT_ERR_INVAL  NULL notifier, or an address too long for sun_path
 *   GT_ERR_IO     socket() failed
 * On any error the notifier is left off, so send and close are safe. */
gt_status gt_sd_notify_open(gt_sd_notify *notifier, const char *notify_socket);

/* Send one message ("READY=1", "WATCHDOG=1", "STOPPING=1") as one datagram,
 * without its '\0' and without waiting.
 *   GT_OK        sent, or the notifier is off
 *   GT_ERR_INVAL NULL notifier or message
 *   GT_ERR_IO    the send failed (nobody listening, or no room) */
gt_status gt_sd_notify_send(gt_sd_notify *notifier, const char *message);

/* Close the socket and turn the notifier off. Safe twice; NULL is safe. */
void      gt_sd_notify_close(gt_sd_notify *notifier);

#endif
