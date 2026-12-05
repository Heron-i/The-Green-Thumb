/* The hub's saved per-sensor state: encode and decode (see hub_state.h for
 * the layout and why it exists).
 *
 * Purpose: turn a gt_hub_state into the 56 bytes of hub.state and back. As
 * in log_record.c, fields are written one byte at a time, lowest byte
 * first, instead of copying the struct, so compiler padding never reaches
 * the file; and a CRC-32 over the rest lets a restarted hub refuse a
 * damaged file instead of trusting a wrong counter.
 *
 * Encode and decode are pure byte packing. gt_hub_state_write and _read
 * at the bottom are the only parts that touch the file: write goes to a
 * temporary file and rename()s it into place, so the file is always whole. */
#include "hub_state.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

/* 1 if `path` is usable: not empty and at most GT_HUB_STATE_PATH_MAX long,
 * so "<path>.tmp" fits in the buffers below. */
static int state_path_ok(const char *path)
{
    size_t path_len = strlen(path);
    return path_len > 0 && path_len <= GT_HUB_STATE_PATH_MAX;
}

/* Run `close` or `unlink` during clean-up without letting it overwrite
 * the errno of the failure the caller will report. */
static void close_keep_errno(int fd)
{
    int saved_errno = errno;
    close(fd);
    errno = saved_errno;
}

static void unlink_keep_errno(const char *path)
{
    int saved_errno = errno;
    unlink(path);
    errno = saved_errno;
}

/* Write all `size` bytes to fd. write() may take fewer bytes than asked
 * (rare for 56 bytes on tmpfs, but allowed), so loop. `ssize_t` is a signed
 * size: a byte count, or -1 on error. Returns 1 on success, 0 on error
 * (errno set by write). */
static int write_all(int fd, const uint8_t *bytes, size_t size)
{
    size_t done = 0;
    /* Invariant: bytes[0..done-1] are written. */
    while (done < size) {
        ssize_t written = write(fd, &bytes[done], size - done);
        if (written < 0) {
            if (errno == EINTR) {
                continue;   /* a signal cut the call short: try again */
            }
            return 0;
        }
        done += (size_t)written;
    }
    return 1;
}

/* Encode, write "<path>.tmp", then rename it over `path` (see
 * hub_state.h). O_TRUNC empties a .tmp left by an earlier failed try;
 * O_CLOEXEC keeps the fd out of any program this process might exec. */
gt_status gt_hub_state_write(const char *path, const gt_hub_state *state)
{
    if (path == NULL || state == NULL || !state_path_ok(path)) {
        return GT_ERR_INVAL;
    }
    uint8_t bytes[GT_HUB_STATE_SIZE];
    gt_hub_state_encode(state, bytes);   /* can't fail: both args are set */
    char tmp_path[GT_HUB_STATE_PATH_MAX + 8];
    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", path);

    int tmp_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (tmp_fd < 0) {
        return GT_ERR_IO;
    }
    if (!write_all(tmp_fd, bytes, sizeof bytes)) {
        close_keep_errno(tmp_fd);
        unlink_keep_errno(tmp_path);
        return GT_ERR_IO;
    }
    if (close(tmp_fd) != 0 || rename(tmp_path, path) != 0) {
        unlink_keep_errno(tmp_path);
        return GT_ERR_IO;
    }
    return GT_OK;
}

/* Read the whole file and decode it (see hub_state.h). It asks for one
 * byte more than GT_HUB_STATE_SIZE, so a file that is too long shows up
 * as one, like a short one. */
gt_status gt_hub_state_read(const char *path, gt_hub_state *state)
{
    if (path == NULL || state == NULL || !state_path_ok(path)) {
        return GT_ERR_INVAL;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return GT_ERR_IO;   /* errno ENOENT: no file, a fresh run */
    }
    uint8_t bytes[GT_HUB_STATE_SIZE + 1];
    size_t total = 0;
    ssize_t got = 0;
    /* Invariant: bytes[0..total-1] hold the start of the file. */
    do {
        got = read(fd, &bytes[total], sizeof bytes - total);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0) {
            close_keep_errno(fd);
            return GT_ERR_IO;
        }
        total += (size_t)got;
    } while (got != 0 && total < sizeof bytes);
    close(fd);
    if (total != GT_HUB_STATE_SIZE) {
        return GT_ERR_CORRUPT;
    }
    return gt_hub_state_decode(bytes, state);
}
