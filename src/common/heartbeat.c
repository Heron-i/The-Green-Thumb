/* 16 B heartbeat encode/decode (see heartbeat.h for the layout).
 *
 * Purpose: turns a gt_hb into the exact bytes a child sends to sup.sock
 * and back (Mechanism E). Fields are written one byte at a time in
 * little-endian order instead of copying the struct, for the same reason
 * as the sensor -> hub message (src/common/ipc_msg.c): the compiler may add
 * padding between struct fields. Decode is the supervisor's first check:
 * anything it rejects is logged as heartbeat_bad and dropped.
 *
 * Pure byte packing: no sockets. The client that sends beats arrives in
 * step E6. */
#include "heartbeat.h"

#include <stddef.h>

/* Write `value` into out[0..3], lowest byte first. The same helper as in
 * src/common/ipc_msg.c, where it is `static` (private to that file), so each
 * codec keeps its own copy. */
static void put_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value);
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

/* Read in[0..3], lowest byte first. Each byte is widened to uint32_t
 * before shifting, so a shift by 24 can't overflow an int. */
static uint32_t get_u32_le(const uint8_t *in)
{
    return (uint32_t)in[0]
         | ((uint32_t)in[1] << 8)
         | ((uint32_t)in[2] << 16)
         | ((uint32_t)in[3] << 24);
}

/* Whether type, child_id and pid make a beat the supervisor would accept:
 * a GT_HB_BEAT from child 1..GT_CHILD_COUNT with a real (non-zero) pid.
 * Shared so encode refuses exactly what decode would reject. */
static int fields_valid(uint8_t type, uint8_t child_id, uint32_t pid)
{
    int type_ok = type == GT_HB_BEAT;
    int child_ok = child_id >= GT_CHILD_STORAGE && child_id <= GT_CHILD_COUNT;
    int pid_ok = pid != 0;
    return type_ok && child_ok && pid_ok;
}

/* Pack `beat` into the 16 wire bytes in `out`. Everything is checked
 * before the first byte is written, so a rejected beat leaves `out`
 * exactly as it was. GT_ERR_INVAL on NULL args or a bad type, child_id
 * or pid. */
gt_status gt_hb_encode(const gt_hb *beat, uint8_t out[GT_HB_SIZE])
{
    if (beat == NULL || out == NULL) {
        return GT_ERR_INVAL;
    }
    if (!fields_valid(beat->type, beat->child_id, beat->pid)) {
        return GT_ERR_INVAL;
    }

    out[0] = GT_HB_MAGIC;
    out[1] = GT_HB_VERSION;
    out[2] = beat->type;
    out[3] = beat->child_id;
    put_u32_le(&out[4], beat->pid);
    put_u32_le(&out[8], beat->progress);
    put_u32_le(&out[12], beat->stall_ms);
    return GT_OK;
}

/* Unpack 16 wire bytes from `in` into `beat`. Every check runs before
 * `beat` is written, so the supervisor never sees a half-decoded beat.
 * GT_ERR_INVAL on NULL args (a caller bug); GT_ERR_CORRUPT on a bad
 * magic, version, type, child_id or pid (bad bytes: the supervisor logs
 * heartbeat_bad and drops the beat). */
gt_status gt_hb_decode(const uint8_t in[GT_HB_SIZE], gt_hb *beat)
{
    if (in == NULL || beat == NULL) {
        return GT_ERR_INVAL;
    }
    uint32_t pid = get_u32_le(&in[4]);
    if (in[0] != GT_HB_MAGIC || in[1] != GT_HB_VERSION
        || !fields_valid(in[2], in[3], pid)) {
        return GT_ERR_CORRUPT;
    }

    beat->type = in[2];
    beat->child_id = in[3];
    beat->pid = pid;
    beat->progress = get_u32_le(&in[8]);
    beat->stall_ms = get_u32_le(&in[12]);
    return GT_OK;
}
