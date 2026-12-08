#ifndef HEARTBEAT_H
#define HEARTBEAT_H

#include <stdint.h>
#include "ipc.h"

/* Heartbeat: the 16 B message every child sends to the supervisor on
 * sup.sock once a second (Mechanism E; Sensor-Pipeline.md -> "Decisions
 * (Mechanism E)"). A beat says "this process is alive and its work loop
 * is turning"; the supervisor kills and restarts a child whose beats stop
 * for 5 s, or whose stall_ms passes 30 s.
 *
 * The codec is step E1; the client that sends beats (end of this file)
 * is step E6.
 *
 * Wire layout, little-endian, written byte by byte (never by struct copy,
 * so compiler padding can't leak onto the wire). Same header order as the
 * sensor -> hub message in ipc.h (magic, version, type), with its own
 * magic, so a beat can never be mistaken for a reading (0xA6) or an
 * on-disk record (0xA7):
 *   off 0  magic     GT_HB_MAGIC
 *   off 1  version   GT_HB_VERSION
 *   off 2  type      GT_HB_BEAT
 *   off 3  child_id  gt_child_id (1-5)
 *   off 4  pid       u32
 *   off 8  progress  u32
 *   off 12 stall_ms  u32
 * Magic and version are written by encode and checked by decode, so they
 * are not struct fields (as with gt_msg). */
#define GT_HB_SIZE    16
#define GT_HB_MAGIC   0xA8
#define GT_HB_VERSION 1

/* The only beat type for now. A byte on the wire, so more can be added. */
#define GT_HB_BEAT 0x01

/* Which process sent the beat: a process role, not a sensor. Kept apart
 * from gt_sensor_id (ipc.h) because storage and the hub have no sensor.
 * The values are also the start order (storage first; the notifier and the
 * web dashboard last: they only read what the others store, so they start
 * after them and stop first). 0 is deliberately not a valid id, so an
 * all-zero buffer never decodes. */
typedef enum {
    GT_CHILD_STORAGE = 1,
    GT_CHILD_HUB     = 2,
    GT_CHILD_LIGHT   = 3,
    GT_CHILD_SOIL    = 4,
    GT_CHILD_NOTIFY  = 5,   /* plant_notify (SMS) */
    GT_CHILD_WEB     = 6    /* web_server (dashboard) */
} gt_child_id;

#define GT_CHILD_COUNT 6   /* ids run 1..GT_CHILD_COUNT */

typedef struct {
    uint8_t  type;       /* GT_HB_BEAT */
    uint8_t  child_id;   /* gt_child_id */
    uint32_t pid;        /* the sender's getpid(); never 0 */
    uint32_t progress;   /* work done so far, for the logs only: readings
                            taken (light, soil), messages accepted (hub),
                            records committed (storage), log records
                            read (notify) */
    uint32_t stall_ms;   /* ms since the child's background worker last
                            finished a pass (storage's flush thread);
                            0 for a child with one thread */
} gt_hb;

/* Fill `out` with the 16 wire bytes for `beat`.
 *   GT_OK        out holds the beat
 *   GT_ERR_INVAL NULL args, a type other than GT_HB_BEAT, a child_id
 *                outside 1..GT_CHILD_COUNT, or pid 0
 * `out` is untouched on failure, so a bad beat is never sent. */
gt_status gt_hb_encode(const gt_hb *beat, uint8_t out[GT_HB_SIZE]);

/* Read the 16 wire bytes in `in` into `beat`.
 *   GT_OK          beat holds the decoded fields
 *   GT_ERR_INVAL   NULL args
 *   GT_ERR_CORRUPT wrong magic or version, a type other than GT_HB_BEAT,
 *                  a child_id outside 1..GT_CHILD_COUNT, or pid 0; the
 *                  supervisor logs these as heartbeat_bad and drops them
 * `beat` is untouched on failure. Whether the pid is the child's current
 * one is the supervisor's check (step E3), not decode's. */
gt_status gt_hb_decode(const uint8_t in[GT_HB_SIZE], gt_hb *beat);

/* ---- Heartbeat client (step E6) ----
 * Each child keeps one gt_hb_client and calls gt_hb_client_tick from its
 * work loop on every pass. When a beat is due (at most once every
 * GT_HB_PERIOD_MS) it sends one beat to sup.sock with a non-blocking
 * sendto() and returns event flags; the caller logs them (the same
 * pattern as gt_ipc_client in ipc.h). sup.sock is AF_UNIX SOCK_DGRAM, so
 * there is no connection: each beat is sent on its own, a supervisor that
 * restarts simply receives the next one, and a hung supervisor can only
 * make beats fail (EAGAIN), never block the child. A beat that fails
 * never stops or slows the child's real work. */
#define GT_HB_PERIOD_MS 1000u

/* The environment variable the supervisor sets for each child: the path
 * of sup.sock. A process started by hand has none, and sends no beats. */
#define GT_HB_SOCK_ENV "GT_SUP_SOCK"

/* Room for a socket path, including its ending '\0'. Linux's limit is
 * 108 bytes (sun_path in struct sockaddr_un). */
#define GT_HB_SOCK_PATH_MAX 108

/* Event flags, like GT_IPC_EV_* in ipc.h: one bit each, ORed together,
 * tested with &. Both are once per spell, so a supervisor that stays
 * away doesn't fill the log. */
#define GT_HB_EV_SEND_ERROR 0x1u   /* first failed beat of a spell:
                                      log heartbeat_send_error errno=N (WARN) */
#define GT_HB_EV_RECONNECT  0x2u   /* first good beat after a failed spell:
                                      log heartbeat_reconnect (INFO) */

typedef struct {
    int      socket_fd;        /* -1 = disabled (no GT_SUP_SOCK): tick
                                  does nothing */
    char     sup_sock_path[GT_HB_SOCK_PATH_MAX];
    uint8_t  child_id;         /* gt_child_id */
    uint32_t pid;              /* getpid(), read once at open */
    uint64_t next_beat_ms;     /* when the next beat is due; 0 = the
                                  first tick sends at once */
    int      in_failed_spell;  /* 1 while beats keep failing */
    int      last_errno;       /* errno of the last failed beat, for the
                                  heartbeat_send_error log line */
} gt_hb_client;

/* Set up a client for this process as `child_id`.
 *   sup_sock_path NULL or "" (GT_SUP_SOCK not set): GT_OK, disabled;
 *   otherwise an unbound SOCK_DGRAM socket is made (non-blocking, and
 *   close-on-exec so programs this child might start don't inherit it).
 *   The supervisor doesn't need to exist yet.
 *   GT_ERR_INVAL  NULL client, a child_id outside 1..GT_CHILD_COUNT, or a
 *                 path too long for a socket address
 *   GT_ERR_IO     socket() failed
 * On any error the client is left disabled, so tick and close are safe. */
gt_status gt_hb_client_open(gt_hb_client *client, gt_child_id child_id,
                            const char *sup_sock_path);

/* Send a beat if one is due at now_ms, carrying progress and stall_ms
 * (see gt_hb). Returns GT_HB_EV_* flags, 0 when nothing to report
 * (including "not due yet", disabled, or NULL client). Never blocks. */
unsigned  gt_hb_client_tick(gt_hb_client *client, uint64_t now_ms,
                            uint32_t progress, uint32_t stall_ms);

/* Close the socket and disable the client. Safe to call twice, and on a
 * client whose open failed. NULL does nothing. */
void      gt_hb_client_close(gt_hb_client *client);

#endif
