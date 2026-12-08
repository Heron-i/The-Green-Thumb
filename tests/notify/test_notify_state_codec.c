/* Unit tests for packing plant_notify's saved state into bytes and back
 * (src/notify/notify_state.c: gt_notify_state_encode / _decode).
 *
 * Purpose: "notification state survives restarts". Everything the notifier
 * must remember (tail cursor, which problems were texted, texts still
 * owed) goes through these two functions; a field lost or misplaced here
 * means a repeated or a missing text after a restart. The rules
 * (notify_state.h): the pinned layout; a round trip gives back every saved
 * field; a damaged file (any byte changed, wrong magic or version, or a
 * value no saved state can hold) is GT_ERR_CORRUPT and changes nothing;
 * decode keeps the started policy's settings, callback and totals, and a
 * no-data text still active comes back as a silent policy. Run under make
 * test / asan / memcheck. Implements NSC-01 through NSC-07. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "log_record.h"
#include "notify_outbox.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"
#include "notify_state.h"
#include "notify_state_harness.h"

#define CRC_OFFSET    (GT_NOTIFY_STATE_SIZE - 4u)
#define CURSOR_OFF    8u
#define CONDS_OFF     72u
#define POLICY_OFF    152u
#define OUTBOX_OFF    224u
#define ENTRY_SIZE    56u
#define ENTRIES_OFF   (OUTBOX_OFF + 8u)

/* Little-endian u32 at bytes[offset]. */
static uint32_t read_u32(const uint8_t *bytes, size_t offset)
{
    return (uint32_t)bytes[offset] | ((uint32_t)bytes[offset + 1u] << 8)
         | ((uint32_t)bytes[offset + 2u] << 16) | ((uint32_t)bytes[offset + 3u] << 24);
}

/* Rewrite the CRC after a test changed a byte on purpose, so only the
 * content check can catch the change. */
static void reseal(uint8_t *bytes)
{
    uint32_t crc = gt_crc32(bytes, CRC_OFFSET);
    bytes[CRC_OFFSET] = (uint8_t)crc;
    bytes[CRC_OFFSET + 1u] = (uint8_t)(crc >> 8);
    bytes[CRC_OFFSET + 2u] = (uint8_t)(crc >> 16);
    bytes[CRC_OFFSET + 3u] = (uint8_t)(crc >> 24);
}

/* The encoding of state_fill's state. */
static void filled_bytes(uint8_t bytes[GT_NOTIFY_STATE_SIZE])
{
    static gt_log_cursor cursor;
    static gt_notify_policy policy;
    static decision_recorder rec;
    static gt_outbox outbox;
    state_fill(&cursor, &policy, &rec, &outbox);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, bytes), GT_OK);
}

/* Decode `bytes` into a blank target marked with sentinels; returns the
 * status and checks that a refused decode left the target alone. */
static gt_status decode_marked(const uint8_t bytes[GT_NOTIFY_STATE_SIZE])
{
    static gt_log_cursor cursor;
    static gt_notify_policy policy;
    static decision_recorder rec;
    static gt_outbox outbox;
    state_blank(&cursor, &policy, &rec, &outbox);
    cursor.offset = 999u;
    policy.log_now_us = 777u;
    outbox.next_id = 555u;
    gt_status status = gt_notify_state_decode(bytes, &cursor, &policy, &outbox);
    if (status != GT_OK) {
        CHECK_EQ(cursor.offset, 999u);
        CHECK_EQ(policy.log_now_us, 777u);
        CHECK_EQ(outbox.next_id, 555u);
    }
    return status;
}

/* ---- NSC-01: a round trip gives back every saved field ----
 * state_fill's state (every field its own value), encoded and decoded into
 * a fresh cursor, policy and outbox: all saved fields match. An empty
 * state round-trips too. */
static void test_nsc01_round_trip(void)
{
    static gt_log_cursor cursor, decoded_cursor;
    static gt_notify_policy policy, decoded_policy;
    static decision_recorder rec, decoded_rec;
    static gt_outbox outbox, decoded_outbox;
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];

    state_fill(&cursor, &policy, &rec, &outbox);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, bytes), GT_OK);
    state_blank(&decoded_cursor, &decoded_policy, &decoded_rec, &decoded_outbox);
    CHECK_EQ(gt_notify_state_decode(bytes, &decoded_cursor, &decoded_policy, &decoded_outbox),
             GT_OK);
    check_state_equal(&cursor, &policy, &outbox, &decoded_cursor, &decoded_policy,
                      &decoded_outbox);

    state_blank(&cursor, &policy, &rec, &outbox);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, bytes), GT_OK);
    state_fill(&decoded_cursor, &decoded_policy, &decoded_rec, &decoded_outbox);
    CHECK_EQ(gt_notify_state_decode(bytes, &decoded_cursor, &decoded_policy, &decoded_outbox),
             GT_OK);
    check_state_equal(&cursor, &policy, &outbox, &decoded_cursor, &decoded_policy,
                      &decoded_outbox);
    CHECK_EQ(decoded_policy.silent, 0);
}

/* ---- NSC-02: the layout is pinned ----
 * Magic, version, zero spares; the cursor's segment name at 8 and offset
 * at 40; last_seq at 64; dry notified at 72; the policy flags at 152
 * (0x0B: low-light day, clear held, soil offline held); next_id at 224;
 * slot 0 (waiting, id 3) at 232; the last slot in flight; the CRC at 1128
 * over everything before it. */
static void test_nsc02_layout_pinned(void)
{
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    filled_bytes(bytes);

    CHECK_EQ(bytes[0], 0x4Eu);
    CHECK_EQ(bytes[1], 1u);
    /* Invariant: header spare bytes 2 .. spare_index - 1 are zero. */
    for (size_t spare_index = 2; spare_index < 8u; spare_index++) {
        CHECK_EQ(bytes[spare_index], 0u);
    }
    CHECK(memcmp(&bytes[CURSOR_OFF], "log-20241004.bin", 17u) == 0);
    CHECK_EQ(read_u32(bytes, CURSOR_OFF + 32u), 184u);
    CHECK_EQ(read_u32(bytes, CURSOR_OFF + 36u), 0u);
    CHECK_EQ(read_u32(bytes, CURSOR_OFF + 56u), 41u);
    CHECK_EQ(bytes[CURSOR_OFF + 60u], 1u);
    CHECK_EQ(bytes[CONDS_OFF], 1u);
    CHECK_EQ(bytes[POLICY_OFF], 0x0Bu);
    CHECK_EQ(read_u32(bytes, OUTBOX_OFF), 5u);
    CHECK_EQ(bytes[ENTRIES_OFF], GT_OUTBOX_WAITING);
    CHECK_EQ(read_u32(bytes, ENTRIES_OFF + 4u), 3u);
    CHECK_EQ(read_u32(bytes, ENTRIES_OFF + 8u), 2u);
    CHECK_EQ(bytes[ENTRIES_OFF + 32u], GT_NOTIFY_WATERED);
    CHECK_EQ(bytes[ENTRIES_OFF + (GT_OUTBOX_MAX - 1u) * ENTRY_SIZE], GT_OUTBOX_IN_FLIGHT);
    CHECK_EQ(read_u32(bytes, CRC_OFFSET), gt_crc32(bytes, CRC_OFFSET));
}

/* ---- NSC-03: any single changed byte is refused ----
 * Each of the 1132 bytes in turn has one bit flipped: decode is
 * GT_ERR_CORRUPT every time, and the target keeps its sentinels. */
static void test_nsc03_any_flipped_byte_corrupt(void)
{
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    filled_bytes(bytes);
    uint32_t accepted = 0;

    /* Invariant: flipping any byte before byte_index was refused (accepted counts misses). */
    for (size_t byte_index = 0; byte_index < GT_NOTIFY_STATE_SIZE; byte_index++) {
        bytes[byte_index] ^= 0x01u;
        if (decode_marked(bytes) != GT_ERR_CORRUPT) {
            accepted++;
        }
        bytes[byte_index] ^= 0x01u;
    }

    CHECK_EQ(accepted, 0u);
    CHECK_EQ(decode_marked(bytes), GT_OK);
}

/* ---- NSC-04: wrong magic or version is refused even with a good CRC ---- */
static void test_nsc04_wrong_magic_or_version(void)
{
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    filled_bytes(bytes);
    bytes[0] = 'H';
    reseal(bytes);
    CHECK_EQ(decode_marked(bytes), GT_ERR_CORRUPT);

    filled_bytes(bytes);
    bytes[1] = 2u;
    reseal(bytes);
    CHECK_EQ(decode_marked(bytes), GT_ERR_CORRUPT);
}

/* ---- NSC-05: impossible values are refused even with a good CRC ----
 * A slot state of 3, a queued message kind past the last, a queued sensor
 * id of 3, a held clear's kind past the last, a segment name filling all
 * 32 bytes (no NUL): each GT_ERR_CORRUPT. */
static void test_nsc05_impossible_values_corrupt(void)
{
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    const size_t positions[] = {
        ENTRIES_OFF,                  /* slot 0's state */
        ENTRIES_OFF + 32u,            /* slot 0's msg kind */
        ENTRIES_OFF + 33u,            /* slot 0's msg sensor_id */
        POLICY_OFF + 48u,             /* dry_clear_msg kind */
        CURSOR_OFF + 31u,             /* the segment name's last byte */
    };
    const uint8_t bad_values[] = { 3u, GT_NOTIFY_KIND_COUNT, 3u, GT_NOTIFY_KIND_COUNT, 'x' };

    /* Invariant: each bad value before case_index was refused. */
    for (size_t case_index = 0; case_index < sizeof positions / sizeof positions[0];
         case_index++) {
        filled_bytes(bytes);
        bytes[positions[case_index]] = bad_values[case_index];
        reseal(bytes);
        CHECK_EQ(decode_marked(bytes), GT_ERR_CORRUPT);
    }
}

/* ---- NSC-06: decode keeps settings and totals; no-data resumes ----
 * Saved with a no-data text still active (no_data.notified). Decoded into
 * a started policy with a total already counted: its cfg, totals and
 * monotonic time are kept, as are the outbox's totals; the policy comes
 * back silent, so the next records CANCEL no-data and text "data resumed". */
static void test_nsc06_keeps_runtime_and_resumes(void)
{
    static gt_log_cursor cursor, decoded_cursor;
    static gt_notify_policy policy, decoded_policy;
    static decision_recorder rec, decoded_rec;
    static gt_outbox outbox, decoded_outbox;
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];

    state_fill(&cursor, &policy, &rec, &outbox);
    policy.no_data.notified = 1;
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, bytes), GT_OK);

    state_blank(&decoded_cursor, &decoded_policy, &decoded_rec, &decoded_outbox);
    decoded_policy.sent = 7u;
    decoded_outbox.queued = 3u;
    CHECK_EQ(gt_notify_state_decode(bytes, &decoded_cursor, &decoded_policy, &decoded_outbox),
             GT_OK);
    CHECK_EQ(decoded_policy.sent, 7u);
    CHECK_EQ(decoded_outbox.queued, 3u);
    CHECK_EQ(decoded_policy.cfg.cooldown_us, GT_NOTIFY_COOLDOWN_US);
    CHECK_EQ(decoded_policy.last_records_mono_us, POLICY_MONO0_US);
    CHECK(decoded_policy.ctx == &decoded_rec);
    CHECK_EQ(decoded_policy.silent, 1);

    gt_notify_policy_records(&decoded_policy, decoded_policy.log_now_us + POLICY_MIN_US,
                             POLICY_MONO0_US + POLICY_MIN_US);
    CHECK_EQ(count_decisions(&decoded_rec, GT_NOTIFY_CANCEL, GT_NOTIFY_NO_DATA), 1u);
    CHECK_EQ(count_decisions(&decoded_rec, GT_NOTIFY_SEND, GT_NOTIFY_DATA_RESUMED), 1u);
}

/* ---- NSC-07: NULL arguments are GT_ERR_INVAL ---- */
static void test_nsc07_null_args(void)
{
    static gt_log_cursor cursor;
    static gt_notify_policy policy;
    static decision_recorder rec;
    static gt_outbox outbox;
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    state_fill(&cursor, &policy, &rec, &outbox);

    CHECK_EQ(gt_notify_state_encode(NULL, &policy, &outbox, bytes), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_encode(&cursor, NULL, &outbox, bytes), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, NULL, bytes), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_encode(&cursor, &policy, &outbox, bytes), GT_OK);
    CHECK_EQ(gt_notify_state_decode(NULL, &cursor, &policy, &outbox), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_decode(bytes, NULL, &policy, &outbox), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_decode(bytes, &cursor, NULL, &outbox), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_decode(bytes, &cursor, &policy, NULL), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    { "NSC-01", "round trip gives back every saved field",  test_nsc01_round_trip },
    { "NSC-02", "the layout is pinned",                     test_nsc02_layout_pinned },
    { "NSC-03", "any single changed byte is refused",       test_nsc03_any_flipped_byte_corrupt },
    { "NSC-04", "wrong magic or version refused",           test_nsc04_wrong_magic_or_version },
    { "NSC-05", "impossible values refused, good CRC",      test_nsc05_impossible_values_corrupt },
    { "NSC-06", "keeps settings, totals; no-data resumes",  test_nsc06_keeps_runtime_and_resumes },
    { "NSC-07", "NULL arguments are GT_ERR_INVAL",          test_nsc07_null_args },
};

int main(void)
{
    return RUN_TESTS(tests);
}
