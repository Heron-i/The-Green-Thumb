/* Unit tests for decoding the 16 B heartbeat (src/common/heartbeat.c):
 * gt_hb_decode.
 *
 * Purpose: prove decode reads every field from its documented offset
 * (heartbeat.h), undoes encode exactly, and rejects any beat the
 * supervisor must drop (logged as heartbeat_bad) without touching the
 * output. Pure byte unpacking: no sockets. Run under make test / asan /
 * memcheck. Implements HBD-01 through HBD-08. Encoding is in
 * test_hb_encode.c.
 *
 * What these tests cannot prove: rejection of a short or long datagram,
 * or of a beat from a child's old pid. Those are the supervisor's checks
 * (steps E3 and E8). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "heartbeat.h"

/* ---- HBD-01: decode undoes encode ----
 * Every child_id, each at the low end (pid 1, progress and stall_ms 0) and
 * the high end (all three UINT32_MAX) of the u32 fields, comes back field
 * for field. */
static void test_hbd01_round_trip(void)
{
    const uint32_t low_and_high[] = { 0, UINT32_MAX };

    /* Invariant: every child_id below child_id has passed at both ends. */
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        for (size_t end_index = 0; end_index < 2; end_index++) {
            uint32_t field_value = low_and_high[end_index];
            gt_hb original = { .type = GT_HB_BEAT, .child_id = child_id,
                               .pid = field_value == 0 ? 1 : field_value,
                               .progress = field_value, .stall_ms = field_value };
            uint8_t wire[GT_HB_SIZE];
            gt_hb decoded;

            CHECK_EQ(gt_hb_encode(&original, wire), GT_OK);
            CHECK_EQ(gt_hb_decode(wire, &decoded), GT_OK);
            CHECK_EQ(decoded.type, original.type);
            CHECK_EQ(decoded.child_id, original.child_id);
            CHECK_EQ(decoded.pid, original.pid);
            CHECK_EQ(decoded.progress, original.progress);
            CHECK_EQ(decoded.stall_ms, original.stall_ms);
        }
    }
}

/* A valid storage beat written out by hand from the heartbeat.h layout:
 * pid 0x04030201, progress 0x08070605, stall_ms 0x0C0B0A09. HBD-03..07
 * copy it and break one field. */
static const uint8_t VALID_WIRE[GT_HB_SIZE] = {
    GT_HB_MAGIC, GT_HB_VERSION, GT_HB_BEAT, GT_CHILD_STORAGE,
    0x01, 0x02, 0x03, 0x04,    /* pid, lowest byte first */
    0x05, 0x06, 0x07, 0x08,    /* progress */
    0x09, 0x0A, 0x0B, 0x0C,    /* stall_ms */
};

/* ---- HBD-02: hand-built bytes decode ----
 * Checks decode against the documented layout directly, so a matching bug
 * in encode and decode (which HBD-01 alone would miss) still fails. */
static void test_hbd02_hand_built_bytes(void)
{
    gt_hb decoded;

    CHECK_EQ(gt_hb_decode(VALID_WIRE, &decoded), GT_OK);
    CHECK_EQ(decoded.type, GT_HB_BEAT);
    CHECK_EQ(decoded.child_id, GT_CHILD_STORAGE);
    CHECK_EQ(decoded.pid, 0x04030201u);
    CHECK_EQ(decoded.progress, 0x08070605u);
    CHECK_EQ(decoded.stall_ms, 0x0C0B0A09u);
}

/* Decode `wire`, which must be rejected as GT_ERR_CORRUPT, and check the
 * output struct is left exactly as it was: pre-filled with 0x5A, so any
 * field decode wrote shows up in the memcmp. */
static void check_rejected_untouched(const uint8_t wire[GT_HB_SIZE])
{
    gt_hb untouched;
    gt_hb decoded;
    memset(&untouched, 0x5A, sizeof untouched);
    memset(&decoded, 0x5A, sizeof decoded);

    CHECK_EQ(gt_hb_decode(wire, &decoded), GT_ERR_CORRUPT);
    CHECK(memcmp(&decoded, &untouched, sizeof decoded) == 0);
}

/* ---- HBD-03: a reading's or a record's magic is rejected ----
 * 0xA6 (the sensor -> hub message) and 0xA7 (the on-disk record) are the
 * two most likely wrong senders on a Green Thumb socket; 0x00 is an
 * all-zero buffer. None may ever pass as a heartbeat. */
static void test_hbd03_bad_magic_rejected(void)
{
    const uint8_t wrong_magics[] = { 0xA6, 0xA7, 0x00 };

    for (size_t magic_index = 0; magic_index < sizeof wrong_magics; magic_index++) {
        uint8_t wire[GT_HB_SIZE];
        memcpy(wire, VALID_WIRE, sizeof wire);
        wire[0] = wrong_magics[magic_index];
        check_rejected_untouched(wire);
    }
}

/* ---- HBD-04: a bad version is rejected ----
 * Version 0 and version 2 (a newer child than this supervisor) are both
 * dropped rather than guessed at. */
static void test_hbd04_bad_version_rejected(void)
{
    const uint8_t wrong_versions[] = { 0, GT_HB_VERSION + 1 };

    for (size_t version_index = 0; version_index < sizeof wrong_versions; version_index++) {
        uint8_t wire[GT_HB_SIZE];
        memcpy(wire, VALID_WIRE, sizeof wire);
        wire[1] = wrong_versions[version_index];
        check_rejected_untouched(wire);
    }
}

/* ---- HBD-05: an unknown type is rejected ----
 * Type 0 and type 2 are not GT_HB_BEAT, the same pair HBE-04 refuses to
 * encode. */
static void test_hbd05_unknown_type_rejected(void)
{
    const uint8_t unknown_types[] = { 0x00, 0x02 };

    for (size_t type_index = 0; type_index < sizeof unknown_types; type_index++) {
        uint8_t wire[GT_HB_SIZE];
        memcpy(wire, VALID_WIRE, sizeof wire);
        wire[2] = unknown_types[type_index];
        check_rejected_untouched(wire);
    }
}

/* ---- HBD-06: a bad child_id is rejected ----
 * 0 and GT_CHILD_COUNT + 1 (5), just outside 1..4, so an off-by-one in
 * either bound fails here. */
static void test_hbd06_bad_child_id_rejected(void)
{
    const uint8_t bad_child_ids[] = { 0, GT_CHILD_COUNT + 1 };

    for (size_t id_index = 0; id_index < sizeof bad_child_ids; id_index++) {
        uint8_t wire[GT_HB_SIZE];
        memcpy(wire, VALID_WIRE, sizeof wire);
        wire[3] = bad_child_ids[id_index];
        check_rejected_untouched(wire);
    }
}

/* ---- HBD-07: pid 0 is rejected ----
 * All four pid bytes zeroed. No real process has pid 0, so this beat
 * can't be from a child the supervisor started. */
static void test_hbd07_pid_zero_rejected(void)
{
    uint8_t wire[GT_HB_SIZE];
    memcpy(wire, VALID_WIRE, sizeof wire);
    memset(&wire[4], 0, 4);
    check_rejected_untouched(wire);
}

/* ---- HBD-08: NULL arguments are rejected ----
 * A caller bug, so GT_ERR_INVAL (not GT_ERR_CORRUPT, which means bad
 * bytes from a sender). */
static void test_hbd08_null_args(void)
{
    gt_hb decoded;

    CHECK_EQ(gt_hb_decode(NULL, &decoded), GT_ERR_INVAL);
    CHECK_EQ(gt_hb_decode(VALID_WIRE, NULL), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"HBD-01", "decode undoes encode", test_hbd01_round_trip},
    {"HBD-02", "hand-built bytes decode", test_hbd02_hand_built_bytes},
    {"HBD-03", "a reading or record magic is rejected",
     test_hbd03_bad_magic_rejected},
    {"HBD-04", "a bad version is rejected", test_hbd04_bad_version_rejected},
    {"HBD-05", "an unknown type is rejected", test_hbd05_unknown_type_rejected},
    {"HBD-06", "a bad child_id is rejected", test_hbd06_bad_child_id_rejected},
    {"HBD-07", "pid 0 is rejected", test_hbd07_pid_zero_rejected},
    {"HBD-08", "NULL arguments are rejected", test_hbd08_null_args},
};

int main(void)
{
    return RUN_TESTS(tests);
}
