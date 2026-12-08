#ifndef NOTIFY_STATE_H
#define NOTIFY_STATE_H

#include <stdint.h>
#include "ipc.h"
#include "log_tail.h"
#include "notify_outbox.h"
#include "notify_policy.h"
#include "storage_io.h"

/* plant_notify's saved state: what it must remember across a restart so it
 * neither texts the same thing twice nor forgets a text it still owes.
 *
 * One file, GT_NOTIFY_STATE_NAME in the notifier's own state directory
 * (/var/lib/plantpi-notify, never the log directory). It holds:
 *   - the log tail's cursor (where to carry on reading),
 *   - the policy's saved fields (which problems were texted and when, held
 *     alerts, the last watering and low-light day; notify_policy.h),
 *   - the outbox (texts not yet sent, with their retry times).
 * The engine's and the watering detector's state are not saved: plant_notify
 * rebuilds them at startup by replaying recent log segments.
 *
 * Like hub_state.h, fields are packed byte by byte, lowest byte first, and
 * a CRC-32 at the end lets a restart refuse a damaged file. Unlike the
 * hub's tmpfs file, this one lives on the SD card, so the write is
 * durable: "<name>.tmp", fsync, rename over the name, fsync the directory.
 * A power cut at any point leaves either the old file or the new one,
 * whole.
 *
 * Layout (GT_NOTIFY_STATE_SIZE bytes; u32/u64 little-endian):
 *   off    0  header      magic 'N' (0x4E), version, 6 spare
 *   off    8  cursor      segment[32] (NUL-terminated), offset u64,
 *                         last_record_offset u64, last_timestamp_us u64,
 *                         last_seq u32, has_seq u8, 3 spare      (64)
 *   off   72  conditions  dry, wet, no_data, offline light, offline soil;
 *                         each notified u8, 7 spare, last_sent_us u64 (5 x 16)
 *   off  152  policy      flags u8 (bit0 has_low_light_day, bit1
 *                         dry_clear_held, bit2/3 offline_held light/soil),
 *                         7 spare, low_light_day, last_watered_us,
 *                         log_now_us, offline_since light, offline_since
 *                         soil (u64 each), dry_clear_msg              (72)
 *   off  224  outbox      next_id u32, 4 spare, then 16 entries of 56:
 *                         state u8, 3 spare, id u32, attempts u32, 4 spare,
 *                         created_us u64, next_attempt_us u64, msg
 *   off 1128  crc32       u32, gt_crc32 over bytes 0-1127
 * A msg is 24 bytes: kind u8, sensor_id u8, back_in_range u8, spare u8,
 * value u32, value2 u32, value3 u32, event_us u64. */

#define GT_NOTIFY_STATE_MAGIC   0x4Eu   /* 'N' */
#define GT_NOTIFY_STATE_VERSION 1u
#define GT_NOTIFY_STATE_SIZE    1132u
#define GT_NOTIFY_STATE_NAME    "notify.state"
#define GT_NOTIFY_STATE_TMP     "notify.state.tmp"

/* Pack the cursor, the policy's saved fields and the outbox into out.
 * GT_ERR_INVAL for a NULL argument (out untouched). */
gt_status gt_notify_state_encode(const gt_log_cursor *cursor, const gt_notify_policy *policy,
                                 const gt_outbox *outbox, uint8_t out[GT_NOTIFY_STATE_SIZE]);

/* Unpack into *cursor, the saved fields of *policy and the entries and
 * next_id of *outbox. *policy must already be started
 * (gt_notify_policy_init): its cfg, callback, monotonic time and totals
 * are kept, as are the outbox's totals. A restored no-data text that is
 * still active marks the policy silent, so the next records text "data
 * resumed" as they would have before the restart.
 *   GT_OK          all three filled in
 *   GT_ERR_CORRUPT wrong magic or version, bad CRC, or a value no saved
 *                  state can hold (a kind, sensor or slot state out of
 *                  range, a segment name without its NUL); nothing changed
 *   GT_ERR_INVAL   a NULL argument; nothing changed */
gt_status gt_notify_state_decode(const uint8_t in[GT_NOTIFY_STATE_SIZE], gt_log_cursor *cursor,
                                 gt_notify_policy *policy, gt_outbox *outbox);

/* Encode and write the state durably into the directory behind ops/ctx
 * (see above). GT_OK, GT_ERR_IO (a step failed: GT_NOTIFY_STATE_NAME is
 * still the old file or, if only the final directory fsync failed, the new
 * one, whole either way; the .tmp has been removed if possible), or
 * GT_ERR_INVAL for a NULL argument. */
gt_status gt_notify_state_write_ops(const gt_file_ops *ops, void *ctx, const gt_log_cursor *cursor,
                                    const gt_notify_policy *policy, const gt_outbox *outbox);

/* Read and decode GT_NOTIFY_STATE_NAME (see decode for what is filled in).
 *   GT_OK          loaded
 *   GT_ERR_IO      the file isn't there (*missing_out = 1: a first run) or
 *                  couldn't be listed, opened or read (*missing_out = 0)
 *   GT_ERR_CORRUPT the wrong size, or decode refused it
 *   GT_ERR_INVAL   a NULL argument
 * On anything but GT_OK nothing is changed; start fresh. */
gt_status gt_notify_state_read_ops(const gt_file_ops *ops, void *ctx, gt_log_cursor *cursor,
                                   gt_notify_policy *policy, gt_outbox *outbox, int *missing_out);

#endif
