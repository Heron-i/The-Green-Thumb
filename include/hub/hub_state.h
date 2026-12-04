#ifndef HUB_STATE_H
#define HUB_STATE_H

#include <stdint.h>
#include "ipc.h"

/* The hub's saved per-sensor state (SoakTargets.md, paths that still lose
 * readings, step 2; PF-26).
 *
 * A hub that is killed loses the messages still waiting in its socket, and
 * a new hub used to start with no idea which counter each sensor was at,
 * so it couldn't see that hole. The hub therefore keeps what it knows about
 * each sensor in a small file in the run directory (/run/plantpi/hub.state,
 * a tmpfs, so writing it costs no SD-card I/O). A restarted hub loads it
 * and judges the sensor's next counter against it. The supervisor deletes
 * the file when it starts, so only hub restarts within one supervisor run
 * carry on.
 *
 * This header has the state itself, its 56-byte encoding (pure, like
 * log_record.h), and the two calls that write and read the file. */

#define GT_HUB_STATE_MAGIC   0xA9   /* records use 0xA7, storage messages 0xA8 */
#define GT_HUB_STATE_VERSION 1
#define GT_HUB_STATE_SIZE    56

/* What the hub remembers about one sensor: the part of its tracker
 * (hub.c's sensor_track) a new hub needs to judge the next message. */
typedef struct {
    int      known;             /* 1 once the hub has had a message from it */
    uint32_t expected_counter;  /* the counter its next message should carry */
    int      has_data;          /* 1 once a DATA message has arrived */
    uint64_t last_data_us;      /* wall-clock read time of its latest DATA */
    uint64_t last_seen_us;      /* wall-clock receive time of its latest message */
} gt_hub_sensor_state;

/* One entry per sensor, indexed by sensor_id like the hub's trackers
 * (GT_SENSOR_LIGHT = 1, GT_SENSOR_SOIL = 2). Index 0 ("all") is never used:
 * encode ignores it and decode leaves it all zero. */
typedef struct {
    gt_hub_sensor_state sensors[GT_SENSOR_SOIL + 1];
} gt_hub_state;

/* Write `state` as GT_HUB_STATE_SIZE bytes into `out`.
 *
 * Layout, little-endian, written byte by byte (never by struct copy, so
 * compiler padding never reaches the file):
 *   off 0   magic    GT_HUB_STATE_MAGIC
 *   off 1   version  GT_HUB_STATE_VERSION
 *   off 2   2 spare bytes, 0
 *   off 4   light's 24-byte block, then off 28 soil's, each:
 *             +0  flags  u8: bit 0 known, bit 1 has_data
 *             +1  3 spare bytes, 0
 *             +4  expected_counter  u32
 *             +8  last_data_us      u64
 *             +16 last_seen_us      u64
 *   off 52  crc32    u32, gt_crc32 over bytes 0-51
 * GT_ERR_INVAL for NULL args; `out` is untouched on failure. */
gt_status gt_hub_state_encode(const gt_hub_state *state, uint8_t out[GT_HUB_STATE_SIZE]);

/* Read GT_HUB_STATE_SIZE bytes into `state`. GT_ERR_CORRUPT for a bad
 * magic, version or CRC (a file from another build, or damaged), and
 * GT_ERR_INVAL for NULL args; `state` is untouched on failure. */
gt_status gt_hub_state_decode(const uint8_t in[GT_HUB_STATE_SIZE], gt_hub_state *state);

/* The longest state path accepted; "<path>.tmp" must also fit. */
#define GT_HUB_STATE_PATH_MAX 200

/* Save `state` to the file at `path`: encode it, write it to
 * "<path>.tmp", then rename() that over `path`. A rename replaces the old
 * file in one step, so a hub killed at any moment leaves either the old
 * file or the new one, never half of one. No fsync: the file lives on
 * tmpfs, and a power cut ends the supervisor run it belongs to anyway.
 *   GT_OK        `path` holds the new state
 *   GT_ERR_IO    creating, writing or renaming failed (errno says why;
 *                no .tmp is left behind)
 *   GT_ERR_INVAL NULL args, or an empty path or one over
 *                GT_HUB_STATE_PATH_MAX characters */
gt_status gt_hub_state_write(const char *path, const gt_hub_state *state);

/* Load the state saved at `path` into *state.
 *   GT_OK          *state filled
 *   GT_ERR_IO      the file can't be opened or read; errno is ENOENT when
 *                  it simply isn't there (a fresh supervisor run)
 *   GT_ERR_CORRUPT the file isn't exactly GT_HUB_STATE_SIZE bytes, or
 *                  gt_hub_state_decode refuses it
 *   GT_ERR_INVAL   NULL args, or an empty or too-long path
 * *state is untouched on failure. */
gt_status gt_hub_state_read(const char *path, gt_hub_state *state);

/* Where the running hub saves its state, and whether saving is failing.
 * hub_main owns it; the rx loop saves after every accepted message
 * (hub_reader.c) and logs hub_state_write_error once per failing spell:
 * write_failing is 1 from the first failed write until one succeeds. */
typedef struct {
    const char *path;            /* e.g. "/run/plantpi/hub.state" */
    int         write_failing;   /* start at 0 */
} gt_hub_state_file;

#endif
