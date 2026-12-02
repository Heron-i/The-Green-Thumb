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
 * This header is the codec only (step E1). The client that sends beats
 * arrives in step E6.
 *
 * Wire layout, little-endian, written byte by byte (never by struct copy,
 * so compiler padding can't leak onto the wire). Same header order as the
 * sensor -> hub message in ipc.h (magic, version, type), with its own
 * magic, so a beat can never be mistaken for a reading (0xA6) or an
 * on-disk record (0xA7):
 *   off 0  magic     GT_HB_MAGIC
 *   off 1  version   GT_HB_VERSION
 *   off 2  type      GT_HB_BEAT
 *   off 3  child_id  gt_child_id (1-4)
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
 * The values are also the start order (storage first, soil last). 0 is
 * deliberately not a valid id, so an all-zero buffer never decodes. */
typedef enum {
    GT_CHILD_STORAGE = 1,
    GT_CHILD_HUB     = 2,
    GT_CHILD_LIGHT   = 3,
    GT_CHILD_SOIL    = 4
} gt_child_id;

#define GT_CHILD_COUNT 4   /* ids run 1..GT_CHILD_COUNT */

typedef struct {
    uint8_t  type;       /* GT_HB_BEAT */
    uint8_t  child_id;   /* gt_child_id */
    uint32_t pid;        /* the sender's getpid(); never 0 */
    uint32_t progress;   /* work done so far, for the logs only: readings
                            taken (light, soil), messages accepted (hub),
                            records committed (storage) */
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

#endif
