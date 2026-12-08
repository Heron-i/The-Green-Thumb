#ifndef NOTIFY_STATE_HARNESS_H
#define NOTIFY_STATE_HARNESS_H

/* Shared setup for the saved-state tests (tests/notify/test_notify_state_*.c).
 *
 * A saved state is three things: the log tail's cursor, the policy's saved
 * fields and the outbox. state_fill sets every saved field of all three to
 * a different, recognisable value (so a field written to the wrong place
 * or forgotten shows up); state_blank makes fresh ones to decode into;
 * check_state_equal compares the saved fields, one CHECK each.
 *
 * Structs are compared field by field, never with memcmp: the compiler
 * may put unused padding bytes between fields, and those can differ. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "log_tail.h"
#include "notify_msg.h"
#include "notify_outbox.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define STATE_T0_US POLICY_T0_US
#define STATE_HOUR  POLICY_HOUR_US

/* A fresh cursor, started policy and empty outbox: the decode target. */
static inline void state_blank(gt_log_cursor *cursor, gt_notify_policy *policy,
                               decision_recorder *rec, gt_outbox *outbox)
{
    memset(cursor, 0, sizeof *cursor);
    policy_start(policy, rec);
    gt_outbox_init(outbox);
}

/* Every saved field set to its own value. */
static inline void state_fill(gt_log_cursor *cursor, gt_notify_policy *policy,
                              decision_recorder *rec, gt_outbox *outbox)
{
    state_blank(cursor, policy, rec, outbox);
    strcpy(cursor->segment, "log-20241004.bin");
    cursor->offset = 184u;
    cursor->has_seq = 1;
    cursor->last_seq = 41u;
    cursor->last_timestamp_us = STATE_T0_US + 123u;
    cursor->last_record_offset = 160u;

    policy->dry = (gt_notify_cond){ .notified = 1, .last_sent_us = STATE_T0_US + 1u * STATE_HOUR };
    policy->wet = (gt_notify_cond){ .notified = 0, .last_sent_us = STATE_T0_US + 2u * STATE_HOUR };
    policy->no_data = (gt_notify_cond){ .notified = 0, .last_sent_us = STATE_T0_US + 3u * STATE_HOUR };
    policy->offline[GT_SENSOR_LIGHT] = (gt_notify_cond){ .notified = 1,
                                                         .last_sent_us = STATE_T0_US + 4u * STATE_HOUR };
    policy->offline[GT_SENSOR_SOIL] = (gt_notify_cond){ .notified = 0,
                                                        .last_sent_us = STATE_T0_US + 5u * STATE_HOUR };
    policy->has_low_light_day = 1;
    policy->low_light_day = 20000u;
    policy->last_watered_us = STATE_T0_US + 6u * STATE_HOUR;
    policy->dry_clear_held = 1;
    policy->dry_clear_msg = (gt_notify_msg){ .kind = GT_NOTIFY_SOIL_DRY_CLEARED,
                                             .sensor_id = GT_SENSOR_SOIL,
                                             .event_us = STATE_T0_US + 7u * STATE_HOUR,
                                             .value = 650u };
    policy->offline_held[GT_SENSOR_LIGHT] = 0;
    policy->offline_held[GT_SENSOR_SOIL] = 1;
    policy->offline_since_us[GT_SENSOR_LIGHT] = STATE_T0_US + 8u * STATE_HOUR;
    policy->offline_since_us[GT_SENSOR_SOIL] = STATE_T0_US + 9u * STATE_HOUR;
    policy->log_now_us = STATE_T0_US + 10u * STATE_HOUR;

    outbox->next_id = 5u;
    outbox->entries[0] = (gt_outbox_entry){
        .state = GT_OUTBOX_WAITING, .id = 3u, .attempts = 2u,
        .created_us = STATE_T0_US + 11u * STATE_HOUR,
        .next_attempt_us = STATE_T0_US + 12u * STATE_HOUR,
        .msg = { .kind = GT_NOTIFY_WATERED, .sensor_id = GT_SENSOR_SOIL,
                 .event_us = STATE_T0_US + 13u * STATE_HOUR, .value = 900u, .value2 = 380u,
                 .value3 = 7u, .back_in_range = 1 } };
    outbox->entries[GT_OUTBOX_MAX - 1u] = (gt_outbox_entry){
        .state = GT_OUTBOX_IN_FLIGHT, .id = 4u, .attempts = 1u,
        .created_us = STATE_T0_US + 14u * STATE_HOUR,
        .next_attempt_us = STATE_T0_US + 14u * STATE_HOUR,
        .msg = { .kind = GT_NOTIFY_SENSOR_OFFLINE, .sensor_id = GT_SENSOR_LIGHT,
                 .event_us = STATE_T0_US + 15u * STATE_HOUR, .value = 10u } };
}

/* One CHECK per message field. */
static inline void check_msg_equal(const gt_notify_msg *expected, const gt_notify_msg *actual)
{
    CHECK_EQ(actual->kind, expected->kind);
    CHECK_EQ(actual->sensor_id, expected->sensor_id);
    CHECK_EQ(actual->event_us, expected->event_us);
    CHECK_EQ(actual->value, expected->value);
    CHECK_EQ(actual->value2, expected->value2);
    CHECK_EQ(actual->value3, expected->value3);
    CHECK_EQ(actual->back_in_range != 0, expected->back_in_range != 0);
}

static inline void check_cond_equal(const gt_notify_cond *expected, const gt_notify_cond *actual)
{
    CHECK_EQ(actual->notified != 0, expected->notified != 0);
    CHECK_EQ(actual->last_sent_us, expected->last_sent_us);
}

/* The saved fields of the three match (runtime fields are not compared). */
static inline void check_state_equal(const gt_log_cursor *expected_cursor,
                                     const gt_notify_policy *expected_policy,
                                     const gt_outbox *expected_outbox,
                                     const gt_log_cursor *cursor, const gt_notify_policy *policy,
                                     const gt_outbox *outbox)
{
    CHECK(strcmp(cursor->segment, expected_cursor->segment) == 0);
    CHECK_EQ(cursor->offset, expected_cursor->offset);
    CHECK_EQ(cursor->has_seq != 0, expected_cursor->has_seq != 0);
    CHECK_EQ(cursor->last_seq, expected_cursor->last_seq);
    CHECK_EQ(cursor->last_timestamp_us, expected_cursor->last_timestamp_us);
    CHECK_EQ(cursor->last_record_offset, expected_cursor->last_record_offset);

    check_cond_equal(&expected_policy->dry, &policy->dry);
    check_cond_equal(&expected_policy->wet, &policy->wet);
    check_cond_equal(&expected_policy->no_data, &policy->no_data);
    /* Invariant: the offline state of sensors below sensor_id matched. */
    for (int sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        check_cond_equal(&expected_policy->offline[sensor_id], &policy->offline[sensor_id]);
        CHECK_EQ(policy->offline_held[sensor_id] != 0,
                 expected_policy->offline_held[sensor_id] != 0);
        CHECK_EQ(policy->offline_since_us[sensor_id], expected_policy->offline_since_us[sensor_id]);
    }
    CHECK_EQ(policy->has_low_light_day != 0, expected_policy->has_low_light_day != 0);
    CHECK_EQ(policy->low_light_day, expected_policy->low_light_day);
    CHECK_EQ(policy->last_watered_us, expected_policy->last_watered_us);
    CHECK_EQ(policy->dry_clear_held != 0, expected_policy->dry_clear_held != 0);
    check_msg_equal(&expected_policy->dry_clear_msg, &policy->dry_clear_msg);
    CHECK_EQ(policy->log_now_us, expected_policy->log_now_us);

    CHECK_EQ(outbox->next_id, expected_outbox->next_id);
    /* Invariant: slots below slot_index matched. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        const gt_outbox_entry *expected = &expected_outbox->entries[slot_index];
        const gt_outbox_entry *actual = &outbox->entries[slot_index];
        CHECK_EQ(actual->state, expected->state);
        if (expected->state != GT_OUTBOX_FREE) {
            CHECK_EQ(actual->id, expected->id);
            CHECK_EQ(actual->attempts, expected->attempts);
            CHECK_EQ(actual->created_us, expected->created_us);
            CHECK_EQ(actual->next_attempt_us, expected->next_attempt_us);
            check_msg_equal(&expected->msg, &actual->msg);
        }
    }
}

#endif
