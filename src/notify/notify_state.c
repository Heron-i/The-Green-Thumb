/* plant_notify's saved state: encode, decode, durable write, read (see
 * notify_state.h for the layout and why it exists).
 *
 * Purpose: let a restarted notifier carry on where it stopped: same place
 * in the log, same memory of which texts went out, same texts still owed.
 * As in hub_state.c, fields are packed one byte at a time, lowest byte
 * first, so compiler padding never reaches the file, and a CRC-32 lets a
 * restart refuse a damaged file. Unlike hub_state.c, all file access goes
 * through the gt_file_ops seam (storage_io.h), so the power-cut tests run
 * on tests/fake_file.h, and the write fsyncs: this file is on the SD card. */
#include "notify_state.h"

#include <stddef.h>
#include <string.h>

#include "log_record.h"   /* gt_crc32 */

/* Where things sit (notify_state.h). */
#define CURSOR_OFF   8u
#define CONDS_OFF    72u
#define COND_SIZE    16u
#define POLICY_OFF   152u
#define OUTBOX_OFF   224u
#define ENTRIES_OFF  (OUTBOX_OFF + 8u)
#define ENTRY_SIZE   56u
#define MSG_SIZE     24u
#define CRC_OFF      (GT_NOTIFY_STATE_SIZE - 4u)

#define FLAG_LOW_LIGHT_DAY 0x01u
#define FLAG_CLEAR_HELD    0x02u
#define FLAG_LIGHT_HELD    0x04u
#define FLAG_SOIL_HELD     0x08u

/* ---- little-endian helpers (the same as hub_state.c's, which keeps them
 * private) ---- */

static void put_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value);
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static void put_u64_le(uint8_t *out, uint64_t value)
{
    put_u32_le(&out[0], (uint32_t)(value));
    put_u32_le(&out[4], (uint32_t)(value >> 32));
}

static uint32_t get_u32_le(const uint8_t *in)
{
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16)
         | ((uint32_t)in[3] << 24);
}

static uint64_t get_u64_le(const uint8_t *in)
{
    return (uint64_t)get_u32_le(&in[0]) | ((uint64_t)get_u32_le(&in[4]) << 32);
}

/* ---- pieces ---- */

static void encode_msg(const gt_notify_msg *msg, uint8_t *out)
{
    out[0] = (uint8_t)msg->kind;
    out[1] = msg->sensor_id;
    out[2] = msg->back_in_range ? 1u : 0u;
    put_u32_le(&out[4], msg->value);
    put_u32_le(&out[8], msg->value2);
    put_u32_le(&out[12], msg->value3);
    put_u64_le(&out[16], msg->event_us);
}

/* 0 if the bytes can't be a saved message (kind or sensor out of range). */
static int decode_msg(const uint8_t *in, gt_notify_msg *msg)
{
    if (in[0] >= GT_NOTIFY_KIND_COUNT || in[1] > GT_SENSOR_SOIL) {
        return 0;
    }
    *msg = (gt_notify_msg){ .kind = (gt_notify_kind)in[0], .sensor_id = in[1],
                            .back_in_range = in[2] != 0, .value = get_u32_le(&in[4]),
                            .value2 = get_u32_le(&in[8]), .value3 = get_u32_le(&in[12]),
                            .event_us = get_u64_le(&in[16]) };
    return 1;
}

/* The segment name up to its NUL, the rest of the 32 bytes zero, so equal
 * cursors always give equal bytes. */
static void encode_cursor(const gt_log_cursor *cursor, uint8_t *out)
{
    size_t name_len = 0;
    /* Invariant: segment[0..name_len-1] are not NUL. */
    while (name_len < GT_FILE_NAME_MAX - 1u && cursor->segment[name_len] != '\0') {
        name_len++;
    }
    memcpy(out, cursor->segment, name_len);
    put_u64_le(&out[32], cursor->offset);
    put_u64_le(&out[40], cursor->last_record_offset);
    put_u64_le(&out[48], cursor->last_timestamp_us);
    put_u32_le(&out[56], cursor->last_seq);
    out[60] = cursor->has_seq ? 1u : 0u;
}

/* 0 unless the name has a NUL with only zeros after it. */
static int decode_cursor(const uint8_t *in, gt_log_cursor *cursor)
{
    size_t name_len = 0;
    /* Invariant: in[0..name_len-1] are not NUL. */
    while (name_len < GT_FILE_NAME_MAX && in[name_len] != 0) {
        name_len++;
    }
    if (name_len == GT_FILE_NAME_MAX) {
        return 0;
    }
    /* Invariant: in[name_len..zero_index-1] are all zero. */
    for (size_t zero_index = name_len; zero_index < GT_FILE_NAME_MAX; zero_index++) {
        if (in[zero_index] != 0) {
            return 0;
        }
    }
    memset(cursor, 0, sizeof *cursor);
    memcpy(cursor->segment, in, GT_FILE_NAME_MAX);
    cursor->offset = get_u64_le(&in[32]);
    cursor->last_record_offset = get_u64_le(&in[40]);
    cursor->last_timestamp_us = get_u64_le(&in[48]);
    cursor->last_seq = get_u32_le(&in[56]);
    cursor->has_seq = in[60] != 0;
    return 1;
}

static void encode_cond(const gt_notify_cond *cond, uint8_t *out)
{
    out[0] = cond->notified ? 1u : 0u;
    put_u64_le(&out[8], cond->last_sent_us);
}

static void decode_cond(const uint8_t *in, gt_notify_cond *cond)
{
    cond->notified = in[0] != 0;
    cond->last_sent_us = get_u64_le(&in[8]);
}

/* The five conditions, in file order: dry, wet, no_data, offline light,
 * offline soil. */
#define COND_COUNT 5u

static void encode_entry(const gt_outbox_entry *entry, uint8_t *out)
{
    if (entry->state == GT_OUTBOX_FREE) {
        return;   /* a free slot is all zeros */
    }
    out[0] = entry->state;
    put_u32_le(&out[4], entry->id);
    put_u32_le(&out[8], entry->attempts);
    put_u64_le(&out[16], entry->created_us);
    put_u64_le(&out[24], entry->next_attempt_us);
    encode_msg(&entry->msg, &out[32]);
}

/* 0 if the slot state is unknown or a used slot's message is impossible. */
static int decode_entry(const uint8_t *in, gt_outbox_entry *entry)
{
    memset(entry, 0, sizeof *entry);
    if (in[0] > GT_OUTBOX_IN_FLIGHT) {
        return 0;
    }
    if (in[0] == GT_OUTBOX_FREE) {
        return 1;
    }
    entry->state = in[0];
    entry->id = get_u32_le(&in[4]);
    entry->attempts = get_u32_le(&in[8]);
    entry->created_us = get_u64_le(&in[16]);
    entry->next_attempt_us = get_u64_le(&in[24]);
    return decode_msg(&in[32], &entry->msg);
}

/* ---- encode / decode ---- */

gt_status gt_notify_state_encode(const gt_log_cursor *cursor, const gt_notify_policy *policy,
                                 const gt_outbox *outbox, uint8_t out[GT_NOTIFY_STATE_SIZE])
{
    if (cursor == NULL || policy == NULL || outbox == NULL || out == NULL) {
        return GT_ERR_INVAL;
    }
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    memset(bytes, 0, sizeof bytes);
    bytes[0] = GT_NOTIFY_STATE_MAGIC;
    bytes[1] = GT_NOTIFY_STATE_VERSION;
    encode_cursor(cursor, &bytes[CURSOR_OFF]);

    const gt_notify_cond *conds[COND_COUNT] = {
        &policy->dry, &policy->wet, &policy->no_data, &policy->offline[GT_SENSOR_LIGHT],
        &policy->offline[GT_SENSOR_SOIL] };
    /* Invariant: conditions below cond_index are written. */
    for (size_t cond_index = 0; cond_index < COND_COUNT; cond_index++) {
        encode_cond(conds[cond_index], &bytes[CONDS_OFF + cond_index * COND_SIZE]);
    }

    uint8_t *policy_bytes = &bytes[POLICY_OFF];
    policy_bytes[0] = (uint8_t)((policy->has_low_light_day ? FLAG_LOW_LIGHT_DAY : 0u)
                                | (policy->dry_clear_held ? FLAG_CLEAR_HELD : 0u)
                                | (policy->offline_held[GT_SENSOR_LIGHT] ? FLAG_LIGHT_HELD : 0u)
                                | (policy->offline_held[GT_SENSOR_SOIL] ? FLAG_SOIL_HELD : 0u));
    put_u64_le(&policy_bytes[8], policy->low_light_day);
    put_u64_le(&policy_bytes[16], policy->last_watered_us);
    put_u64_le(&policy_bytes[24], policy->log_now_us);
    put_u64_le(&policy_bytes[32], policy->offline_since_us[GT_SENSOR_LIGHT]);
    put_u64_le(&policy_bytes[40], policy->offline_since_us[GT_SENSOR_SOIL]);
    encode_msg(&policy->dry_clear_msg, &policy_bytes[48]);

    put_u32_le(&bytes[OUTBOX_OFF], outbox->next_id);
    /* Invariant: slots below slot_index are written. */
    for (size_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        encode_entry(&outbox->entries[slot_index], &bytes[ENTRIES_OFF + slot_index * ENTRY_SIZE]);
    }

    put_u32_le(&bytes[CRC_OFF], gt_crc32(bytes, CRC_OFF));
    memcpy(out, bytes, sizeof bytes);
    return GT_OK;
}

/* Decode into copies and hand them over only once everything checked out,
 * so a refused file changes nothing. */
gt_status gt_notify_state_decode(const uint8_t in[GT_NOTIFY_STATE_SIZE], gt_log_cursor *cursor,
                                 gt_notify_policy *policy, gt_outbox *outbox)
{
    if (in == NULL || cursor == NULL || policy == NULL || outbox == NULL) {
        return GT_ERR_INVAL;
    }
    if (in[0] != GT_NOTIFY_STATE_MAGIC || in[1] != GT_NOTIFY_STATE_VERSION
        || get_u32_le(&in[CRC_OFF]) != gt_crc32(in, CRC_OFF)) {
        return GT_ERR_CORRUPT;
    }
    gt_log_cursor new_cursor;
    gt_notify_policy new_policy = *policy;   /* keeps cfg, callback, totals */
    gt_outbox new_outbox = *outbox;          /* keeps the totals */
    if (!decode_cursor(&in[CURSOR_OFF], &new_cursor)) {
        return GT_ERR_CORRUPT;
    }

    gt_notify_cond conds[COND_COUNT];
    /* Invariant: conditions below cond_index are decoded. */
    for (size_t cond_index = 0; cond_index < COND_COUNT; cond_index++) {
        decode_cond(&in[CONDS_OFF + cond_index * COND_SIZE], &conds[cond_index]);
    }
    new_policy.dry = conds[0];
    new_policy.wet = conds[1];
    new_policy.no_data = conds[2];
    new_policy.offline[GT_SENSOR_LIGHT] = conds[3];
    new_policy.offline[GT_SENSOR_SOIL] = conds[4];
    const uint8_t *policy_bytes = &in[POLICY_OFF];
    uint8_t flags = policy_bytes[0];
    new_policy.has_low_light_day = (flags & FLAG_LOW_LIGHT_DAY) != 0;
    new_policy.dry_clear_held = (flags & FLAG_CLEAR_HELD) != 0;
    new_policy.offline_held[GT_SENSOR_ALL] = 0;
    new_policy.offline_held[GT_SENSOR_LIGHT] = (flags & FLAG_LIGHT_HELD) != 0;
    new_policy.offline_held[GT_SENSOR_SOIL] = (flags & FLAG_SOIL_HELD) != 0;
    new_policy.low_light_day = get_u64_le(&policy_bytes[8]);
    new_policy.last_watered_us = get_u64_le(&policy_bytes[16]);
    new_policy.log_now_us = get_u64_le(&policy_bytes[24]);
    new_policy.offline_since_us[GT_SENSOR_LIGHT] = get_u64_le(&policy_bytes[32]);
    new_policy.offline_since_us[GT_SENSOR_SOIL] = get_u64_le(&policy_bytes[40]);
    if (!decode_msg(&policy_bytes[48], &new_policy.dry_clear_msg)) {
        return GT_ERR_CORRUPT;
    }
    /* A no-data text still active: the next records must end it. */
    new_policy.silent = new_policy.no_data.notified ? 1 : 0;

    new_outbox.next_id = get_u32_le(&in[OUTBOX_OFF]);
    /* Invariant: slots below slot_index are decoded and valid. */
    for (size_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        if (!decode_entry(&in[ENTRIES_OFF + slot_index * ENTRY_SIZE],
                          &new_outbox.entries[slot_index])) {
            return GT_ERR_CORRUPT;
        }
    }

    *cursor = new_cursor;
    *policy = new_policy;
    *outbox = new_outbox;
    return GT_OK;
}

/* ---- the file ---- */

gt_status gt_notify_state_write_ops(const gt_file_ops *ops, void *ctx, const gt_log_cursor *cursor,
                                    const gt_notify_policy *policy, const gt_outbox *outbox)
{
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    if (ops == NULL || gt_notify_state_encode(cursor, policy, outbox, bytes) != GT_OK) {
        return GT_ERR_INVAL;
    }
    int handle = -1;
    if (ops->open(ctx, GT_NOTIFY_STATE_TMP, GT_FILE_CREATE, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    /* Empty a .tmp left by an earlier failed try, write, and make the
     * bytes durable before the rename can make them the real file. */
    if (ops->ftruncate(ctx, handle, 0) != GT_OK
        || ops->pwrite(ctx, handle, 0, bytes, sizeof bytes) != GT_OK
        || ops->fsync(ctx, handle) != GT_OK) {
        ops->close(ctx, handle);
        ops->unlink(ctx, GT_NOTIFY_STATE_TMP);   /* best effort */
        return GT_ERR_IO;
    }
    ops->close(ctx, handle);
    if (ops->rename(ctx, GT_NOTIFY_STATE_TMP, GT_NOTIFY_STATE_NAME) != GT_OK) {
        ops->unlink(ctx, GT_NOTIFY_STATE_TMP);
        return GT_ERR_IO;
    }
    if (ops->fsync_dir(ctx) != GT_OK) {
        return GT_ERR_IO;   /* the rename may not survive a power cut */
    }
    return GT_OK;
}

/* 1 if GT_NOTIFY_STATE_NAME is in the directory listing; -1 if the
 * directory couldn't be listed. */
static int state_file_listed(const gt_file_ops *ops, void *ctx)
{
    char names[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];
    size_t count = 0;
    gt_status status = ops->list(ctx, names, &count);
    if (status != GT_OK && status != GT_ERR_FULL) {
        return -1;
    }
    /* Invariant: none of names[0..name_index-1] is the state file. */
    for (size_t name_index = 0; name_index < count; name_index++) {
        if (strcmp(names[name_index], GT_NOTIFY_STATE_NAME) == 0) {
            return 1;
        }
    }
    return 0;
}

gt_status gt_notify_state_read_ops(const gt_file_ops *ops, void *ctx, gt_log_cursor *cursor,
                                   gt_notify_policy *policy, gt_outbox *outbox, int *missing_out)
{
    if (ops == NULL || cursor == NULL || policy == NULL || outbox == NULL
        || missing_out == NULL) {
        return GT_ERR_INVAL;
    }
    *missing_out = 0;
    int listed = state_file_listed(ops, ctx);
    if (listed <= 0) {
        *missing_out = listed == 0;
        return GT_ERR_IO;
    }
    int handle = -1;
    if (ops->open(ctx, GT_NOTIFY_STATE_NAME, 0, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    uint64_t size = 0;
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    gt_status status = ops->size(ctx, handle, &size);
    if (status == GT_OK && size != GT_NOTIFY_STATE_SIZE) {
        status = GT_ERR_CORRUPT;
    }
    if (status == GT_OK) {
        status = ops->pread(ctx, handle, 0, bytes, sizeof bytes);
    }
    ops->close(ctx, handle);
    if (status == GT_ERR_CORRUPT) {
        return GT_ERR_CORRUPT;
    }
    if (status != GT_OK) {
        return GT_ERR_IO;
    }
    return gt_notify_state_decode(bytes, cursor, policy, outbox);
}
