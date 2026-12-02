/* Unit tests for encoding the 16 B heartbeat (src/common/heartbeat.c):
 * gt_hb_encode.
 *
 * Purpose: prove every field lands at its documented offset (heartbeat.h)
 * in little-endian byte order, and that a beat the supervisor would reject
 * is never sent: a bad type, a bad child_id, pid 0 and NULL arguments fail
 * without touching the output. Pure byte packing: no sockets. Run under
 * make test / asan / memcheck. Implements HBE-01 through HBE-07. Decoding
 * is in test_hb_decode.c.
 *
 * What these tests cannot prove: that a beat crosses sup.sock intact.
 * That arrives with the heartbeat client (step E6, HBC). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "heartbeat.h"

/* ---- HBE-01: the heartbeat is 16 bytes ----
 * Pinned because the supervisor recv()s into a fixed buffer, and any
 * other length is dropped as heartbeat_bad. */
static void test_hbe01_size_is_16(void)
{
    CHECK_EQ(GT_HB_SIZE, 16);
}

/* ---- HBE-02: header bytes 0-3 ----
 * magic, version, type, child_id, one byte each, in that order (the same
 * order as the sensor -> hub message, not the on-disk record's). */
static void test_hbe02_header_bytes(void)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_HUB,
                   .pid = 1234, .progress = 7, .stall_ms = 0 };
    uint8_t wire[GT_HB_SIZE];

    CHECK_EQ(gt_hb_encode(&beat, wire), GT_OK);
    CHECK_EQ(wire[0], GT_HB_MAGIC);
    CHECK_EQ(wire[1], GT_HB_VERSION);
    CHECK_EQ(wire[2], GT_HB_BEAT);
    CHECK_EQ(wire[3], GT_CHILD_HUB);
}

/* ---- HBE-03: u32 fields are little-endian at 4, 8, 12 ----
 * pid, progress, stall_ms. Each value's bytes are all different, so a
 * swapped byte order or a field at the wrong offset changes the result.
 * Little-endian = lowest byte first: 0x04030201 goes out as 01 02 03 04.
 * Storage is used because it is the one child whose stall_ms isn't 0. */
static void test_hbe03_u32_fields_little_endian(void)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_STORAGE,
                   .pid = 0x04030201u, .progress = 0x08070605u,
                   .stall_ms = 0x0C0B0A09u };
    const uint8_t expected_body[12] = { 0x01, 0x02, 0x03, 0x04,    /* pid */
                                        0x05, 0x06, 0x07, 0x08,    /* progress */
                                        0x09, 0x0A, 0x0B, 0x0C };  /* stall_ms */
    uint8_t wire[GT_HB_SIZE];

    CHECK_EQ(gt_hb_encode(&beat, wire), GT_OK);
    CHECK(memcmp(&wire[4], expected_body, sizeof expected_body) == 0);
}

/* ---- HBE-04: an unknown type is rejected ----
 * Type 0 and type 2 (the next one a later version might add) are not
 * GT_HB_BEAT: rejected, and the output buffer is left exactly as it was
 * (all 0x5A), so no half-written beat exists. */
static void test_hbe04_unknown_type_rejected(void)
{
    const uint8_t unknown_types[] = { 0x00, 0x02 };
    uint8_t untouched[GT_HB_SIZE];
    memset(untouched, 0x5A, sizeof untouched);

    for (size_t type_index = 0; type_index < sizeof unknown_types; type_index++) {
        gt_hb beat = { .type = unknown_types[type_index], .child_id = GT_CHILD_LIGHT,
                       .pid = 1234, .progress = 7, .stall_ms = 0 };
        uint8_t wire[GT_HB_SIZE];
        memset(wire, 0x5A, sizeof wire);

        CHECK_EQ(gt_hb_encode(&beat, wire), GT_ERR_INVAL);
        CHECK(memcmp(wire, untouched, sizeof wire) == 0);
    }
}

/* ---- HBE-05: a bad child_id is rejected ----
 * 0 and GT_CHILD_COUNT + 1 (5) are the values just outside the valid
 * range 1..4, so an off-by-one in either bound fails here. The output
 * buffer stays all 0x5A. */
static void test_hbe05_bad_child_id_rejected(void)
{
    const uint8_t bad_child_ids[] = { 0, GT_CHILD_COUNT + 1 };
    uint8_t untouched[GT_HB_SIZE];
    memset(untouched, 0x5A, sizeof untouched);

    for (size_t id_index = 0; id_index < sizeof bad_child_ids; id_index++) {
        gt_hb beat = { .type = GT_HB_BEAT, .child_id = bad_child_ids[id_index],
                       .pid = 1234, .progress = 7, .stall_ms = 0 };
        uint8_t wire[GT_HB_SIZE];
        memset(wire, 0x5A, sizeof wire);

        CHECK_EQ(gt_hb_encode(&beat, wire), GT_ERR_INVAL);
        CHECK(memcmp(wire, untouched, sizeof wire) == 0);
    }
}

/* ---- HBE-06: pid 0 is rejected ----
 * getpid() never returns 0, so a beat with pid 0 means the caller forgot
 * to fill it in. The supervisor matches every beat against the child's
 * current pid, so a pid-0 beat could never count anyway. The output
 * buffer stays all 0x5A. */
static void test_hbe06_pid_zero_rejected(void)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_SOIL,
                   .pid = 0, .progress = 7, .stall_ms = 0 };
    uint8_t untouched[GT_HB_SIZE];
    uint8_t wire[GT_HB_SIZE];
    memset(untouched, 0x5A, sizeof untouched);
    memset(wire, 0x5A, sizeof wire);

    CHECK_EQ(gt_hb_encode(&beat, wire), GT_ERR_INVAL);
    CHECK(memcmp(wire, untouched, sizeof wire) == 0);
}

/* ---- HBE-07: NULL arguments are rejected ----
 * A NULL beat or a NULL output buffer returns GT_ERR_INVAL instead of
 * crashing the child that tried to send. */
static void test_hbe07_null_args(void)
{
    gt_hb beat = { .type = GT_HB_BEAT, .child_id = GT_CHILD_LIGHT,
                   .pid = 1234, .progress = 7, .stall_ms = 0 };
    uint8_t wire[GT_HB_SIZE];

    CHECK_EQ(gt_hb_encode(NULL, wire), GT_ERR_INVAL);
    CHECK_EQ(gt_hb_encode(&beat, NULL), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"HBE-01", "the heartbeat is 16 bytes", test_hbe01_size_is_16},
    {"HBE-02", "header bytes 0-3", test_hbe02_header_bytes},
    {"HBE-03", "u32 fields are little-endian at 4, 8, 12",
     test_hbe03_u32_fields_little_endian},
    {"HBE-04", "an unknown type is rejected", test_hbe04_unknown_type_rejected},
    {"HBE-05", "a bad child_id is rejected", test_hbe05_bad_child_id_rejected},
    {"HBE-06", "pid 0 is rejected", test_hbe06_pid_zero_rejected},
    {"HBE-07", "NULL arguments are rejected", test_hbe07_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
