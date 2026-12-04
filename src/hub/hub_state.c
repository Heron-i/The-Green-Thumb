/* The hub's saved per-sensor state: encode and decode (see hub_state.h for
 * the layout and why it exists).
 *
 * Purpose: turn a gt_hub_state into the 56 bytes of hub.state and back. As
 * in log_record.c, fields are written one byte at a time, lowest byte
 * first, instead of copying the struct, so compiler padding never reaches
 * the file; and a CRC-32 over the rest lets a restarted hub refuse a
 * damaged file instead of trusting a wrong counter.
 *
 * Pure byte packing: no files. */
#include "hub_state.h"

#include <string.h>

#include "log_record.h"   /* gt_crc32 */

/* Where things sit in the 56 bytes (hub_state.h). */
#define HEADER_SIZE      4    /* magic, version, 2 spare */
#define SENSOR_BLOCK     24   /* one sensor's block */
#define CRC_OFFSET       (HEADER_SIZE + 2 * SENSOR_BLOCK)   /* 52 */
#define FLAG_KNOWN       0x01u
#define FLAG_HAS_DATA    0x02u

/* The little-endian helpers below are the same as log_record.c's, which
 * keeps them static (private to that file). */

/* Write `value` into out[0..3], lowest byte first. */
static void put_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value);
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

/* Write a u64 as two little-endian u32 halves, low half first. */
static void put_u64_le(uint8_t *out, uint64_t value)
{
    put_u32_le(&out[0], (uint32_t)(value));
    put_u32_le(&out[4], (uint32_t)(value >> 32));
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

/* Read a u64 from two little-endian u32 halves, low half first. The high
 * half is widened to uint64_t first: shifting a 32-bit value by 32 is
 * undefined in C. */
static uint64_t get_u64_le(const uint8_t *in)
{
    return (uint64_t)get_u32_le(&in[0]) | ((uint64_t)get_u32_le(&in[4]) << 32);
}

/* The block of `sensor_id` starts here: light first, then soil. */
static size_t block_offset(int sensor_id)
{
    return HEADER_SIZE + (size_t)(sensor_id - GT_SENSOR_LIGHT) * SENSOR_BLOCK;
}

/* Write one sensor's 24-byte block into `block` (spare bytes 0). */
static void encode_sensor(const gt_hub_sensor_state *sensor, uint8_t *block)
{
    memset(block, 0, SENSOR_BLOCK);
    block[0] = (uint8_t)((sensor->known ? FLAG_KNOWN : 0u)
                         | (sensor->has_data ? FLAG_HAS_DATA : 0u));
    put_u32_le(&block[4], sensor->expected_counter);
    put_u64_le(&block[8], sensor->last_data_us);
    put_u64_le(&block[16], sensor->last_seen_us);
}

/* Read one sensor's 24-byte block. */
static void decode_sensor(const uint8_t *block, gt_hub_sensor_state *sensor)
{
    sensor->known = (block[0] & FLAG_KNOWN) != 0;
    sensor->has_data = (block[0] & FLAG_HAS_DATA) != 0;
    sensor->expected_counter = get_u32_le(&block[4]);
    sensor->last_data_us = get_u64_le(&block[8]);
    sensor->last_seen_us = get_u64_le(&block[16]);
}

/* Build the bytes in a local buffer and copy them out only at the end, so
 * `out` is untouched on failure (see hub_state.h). */
gt_status gt_hub_state_encode(const gt_hub_state *state, uint8_t out[GT_HUB_STATE_SIZE])
{
    if (state == NULL || out == NULL) {
        return GT_ERR_INVAL;
    }
    uint8_t bytes[GT_HUB_STATE_SIZE];
    memset(bytes, 0, sizeof bytes);
    bytes[0] = GT_HUB_STATE_MAGIC;
    bytes[1] = GT_HUB_STATE_VERSION;
    /* Invariant: the blocks of sensors GT_SENSOR_LIGHT..sensor_id-1 are written. */
    for (int sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        encode_sensor(&state->sensors[sensor_id], &bytes[block_offset(sensor_id)]);
    }
    put_u32_le(&bytes[CRC_OFFSET], gt_crc32(bytes, CRC_OFFSET));
    memcpy(out, bytes, sizeof bytes);
    return GT_OK;
}

/* Check magic, then version, then CRC; decode into a local and copy it
 * out only when all three pass (see hub_state.h). */
gt_status gt_hub_state_decode(const uint8_t in[GT_HUB_STATE_SIZE], gt_hub_state *state)
{
    if (in == NULL || state == NULL) {
        return GT_ERR_INVAL;
    }
    if (in[0] != GT_HUB_STATE_MAGIC || in[1] != GT_HUB_STATE_VERSION) {
        return GT_ERR_CORRUPT;
    }
    if (get_u32_le(&in[CRC_OFFSET]) != gt_crc32(in, CRC_OFFSET)) {
        return GT_ERR_CORRUPT;
    }
    gt_hub_state decoded;
    memset(&decoded, 0, sizeof decoded);   /* index 0 ("all") stays zero */
    /* Invariant: sensors GT_SENSOR_LIGHT..sensor_id-1 are decoded. */
    for (int sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        decode_sensor(&in[block_offset(sensor_id)], &decoded.sensors[sensor_id]);
    }
    *state = decoded;
    return GT_OK;
}
