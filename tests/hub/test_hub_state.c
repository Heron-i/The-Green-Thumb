/* Unit tests for the hub's saved per-sensor state (src/hub/hub_state.c):
 * gt_hub_state_encode and gt_hub_state_decode.
 *
 * Purpose: prove the 56-byte hub.state encoding (hub_state.h) keeps every
 * field a restarted hub needs to judge each sensor's next counter (step 2
 * of SoakTargets.md's lost-reading paths), and that a file from another
 * build or a damaged one is refused instead of giving the hub a wrong
 * baseline. Pure, no files. Run under make test / asan / memcheck.
 * Implements HSE-01 through HSE-03.
 *
 * What these tests cannot prove: writing and reading the real file (HSF,
 * added with the file functions) or the hub using it (HAC, HRD). */
#include <string.h>

#include "check.h"
#include "hub_state.h"
#include "log_record.h"

/* A state with a different, recognisable value in every field: light known
 * with data, soil known with no DATA yet. */
static gt_hub_state sample_state(void)
{
    gt_hub_state state;
    memset(&state, 0, sizeof state);
    state.sensors[GT_SENSOR_LIGHT] = (gt_hub_sensor_state){
        .known = 1, .expected_counter = 0x01020304u, .has_data = 1,
        .last_data_us = 1700000000000000ull, .last_seen_us = 1700000000500000ull };
    state.sensors[GT_SENSOR_SOIL] = (gt_hub_sensor_state){
        .known = 1, .expected_counter = 61, .has_data = 0,
        .last_data_us = 0, .last_seen_us = 1700000000900000ull };
    return state;
}

/* ---- HSE-01: a state survives encode then decode ----
 * Every field comes back. The bytes follow the layout in hub_state.h:
 * magic and version first, light's flags at 4 (known | has_data = 3) and
 * its counter little-endian at 8, soil's flags at 28 (known only = 1), and
 * the CRC at 52 over bytes 0-51. Index 0 decodes as all zero. */
static void test_hse01_round_trip(void)
{
    const gt_hub_state original = sample_state();
    uint8_t bytes[GT_HUB_STATE_SIZE];
    CHECK_EQ(gt_hub_state_encode(&original, bytes), GT_OK);

    CHECK_EQ(bytes[0], GT_HUB_STATE_MAGIC);
    CHECK_EQ(bytes[1], GT_HUB_STATE_VERSION);
    CHECK_EQ(bytes[4], 3);
    CHECK_EQ(bytes[8], 0x04);
    CHECK_EQ(bytes[11], 0x01);
    CHECK_EQ(bytes[28], 1);
    uint32_t stored_crc = (uint32_t)bytes[52] | (uint32_t)bytes[53] << 8
                        | (uint32_t)bytes[54] << 16 | (uint32_t)bytes[55] << 24;
    CHECK(stored_crc == gt_crc32(bytes, 52));

    gt_hub_state decoded;
    memset(&decoded, 0x5A, sizeof decoded);
    CHECK_EQ(gt_hub_state_decode(bytes, &decoded), GT_OK);
    /* Invariant: sensors[GT_SENSOR_LIGHT..sensor_id-1] matched the original. */
    for (int sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        const gt_hub_sensor_state *want = &original.sensors[sensor_id];
        const gt_hub_sensor_state *got = &decoded.sensors[sensor_id];
        CHECK_EQ(got->known, want->known);
        CHECK(got->expected_counter == want->expected_counter);
        CHECK_EQ(got->has_data, want->has_data);
        CHECK(got->last_data_us == want->last_data_us);
        CHECK(got->last_seen_us == want->last_seen_us);
    }
    CHECK_EQ(decoded.sensors[GT_SENSOR_ALL].known, 0);
    CHECK(decoded.sensors[GT_SENSOR_ALL].expected_counter == 0);
}

/* ---- HSE-02: a bad magic, version or CRC is refused ----
 * Each damaged copy is GT_ERR_CORRUPT and leaves the state untouched
 * (pre-filled with a pattern, compared with memcmp). */
static void test_hse02_bad_bytes_refused(void)
{
    const gt_hub_state original = sample_state();
    uint8_t good[GT_HUB_STATE_SIZE];
    CHECK_EQ(gt_hub_state_encode(&original, good), GT_OK);

    uint8_t bad_magic[GT_HUB_STATE_SIZE];
    uint8_t bad_version[GT_HUB_STATE_SIZE];
    uint8_t bad_crc[GT_HUB_STATE_SIZE];
    memcpy(bad_magic, good, sizeof good);
    memcpy(bad_version, good, sizeof good);
    memcpy(bad_crc, good, sizeof good);
    bad_magic[0] = GT_REC_MAGIC;
    bad_version[1] = GT_HUB_STATE_VERSION + 1;
    bad_crc[8] ^= 0x01;   /* light's counter, one bit flipped */

    gt_hub_state decoded;
    gt_hub_state pattern;
    memset(&pattern, 0x5A, sizeof pattern);
    memcpy(&decoded, &pattern, sizeof decoded);
    CHECK_EQ(gt_hub_state_decode(bad_magic, &decoded), GT_ERR_CORRUPT);
    CHECK_EQ(gt_hub_state_decode(bad_version, &decoded), GT_ERR_CORRUPT);
    CHECK_EQ(gt_hub_state_decode(bad_crc, &decoded), GT_ERR_CORRUPT);
    CHECK(memcmp(&decoded, &pattern, sizeof decoded) == 0);
}

/* ---- HSE-03: NULL arguments are rejected ----
 * GT_ERR_INVAL, and encode leaves `out` untouched. */
static void test_hse03_null_args(void)
{
    const gt_hub_state state = sample_state();
    uint8_t bytes[GT_HUB_STATE_SIZE];
    uint8_t pattern[GT_HUB_STATE_SIZE];
    memset(pattern, 0x5A, sizeof pattern);
    memcpy(bytes, pattern, sizeof bytes);
    gt_hub_state decoded;

    CHECK_EQ(gt_hub_state_encode(NULL, bytes), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_encode(&state, NULL), GT_ERR_INVAL);
    CHECK(memcmp(bytes, pattern, sizeof bytes) == 0);
    CHECK_EQ(gt_hub_state_decode(NULL, &decoded), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_decode(bytes, NULL), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"HSE-01", "a state survives encode then decode", test_hse01_round_trip},
    {"HSE-02", "a bad magic, version or CRC is refused", test_hse02_bad_bytes_refused},
    {"HSE-03", "NULL arguments are rejected", test_hse03_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
