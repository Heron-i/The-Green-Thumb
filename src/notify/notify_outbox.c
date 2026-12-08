/* The queue of texts waiting to go out (see notify_outbox.h).
 *
 * Purpose: hold each text the policy decided on until the SMS provider has
 * taken it, one send at a time, retrying failures on a fixed schedule and
 * giving up on a text once it is a day old. Pure logic over a fixed array
 * of GT_OUTBOX_MAX slots; every time comes in as an argument. */
#include "notify_outbox.h"

#include <stddef.h>
#include <string.h>

#define MIN_US (60ull * 1000000u)

void gt_outbox_init(gt_outbox *outbox)
{
    if (outbox == NULL) {
        return;
    }
    memset(outbox, 0, sizeof *outbox);
    outbox->next_id = 1u;
}

uint64_t gt_outbox_retry_delay_us(uint32_t attempts)
{
    static const uint64_t delay_minutes[] = { 1u, 5u, 15u, 60u };
    const uint32_t steps = (uint32_t)(sizeof delay_minutes / sizeof delay_minutes[0]);
    uint32_t step = attempts == 0 ? 0 : attempts - 1u;
    if (step >= steps) {
        step = steps - 1u;   /* every hour after the schedule runs out */
    }
    return delay_minutes[step] * MIN_US;
}

uint32_t gt_outbox_count(const gt_outbox *outbox)
{
    if (outbox == NULL) {
        return 0;
    }
    uint32_t count = 0;
    /* Invariant: count = slots in use below slot_index. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        if (outbox->entries[slot_index].state != GT_OUTBOX_FREE) {
            count++;
        }
    }
    return count;
}

gt_status gt_outbox_add(gt_outbox *outbox, const gt_notify_msg *msg, uint64_t wall_now_us,
                        uint32_t *id_out)
{
    if (outbox == NULL || msg == NULL || (unsigned)msg->kind >= GT_NOTIFY_KIND_COUNT) {
        return GT_ERR_INVAL;
    }
    /* Invariant: every slot below slot_index is in use. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        gt_outbox_entry *entry = &outbox->entries[slot_index];
        if (entry->state == GT_OUTBOX_FREE) {
            *entry = (gt_outbox_entry){ .state = GT_OUTBOX_WAITING, .id = outbox->next_id,
                                        .created_us = wall_now_us,
                                        .next_attempt_us = wall_now_us, .msg = *msg };
            outbox->next_id++;
            outbox->queued++;
            if (id_out != NULL) {
                *id_out = entry->id;
            }
            return GT_OK;
        }
    }
    outbox->refused_full++;
    return GT_ERR_FULL;
}

/* 1 if a sensor's message: those are told apart by sensor_id. */
static int is_sensor_kind(gt_notify_kind kind)
{
    return kind == GT_NOTIFY_SENSOR_OFFLINE || kind == GT_NOTIFY_SENSOR_ONLINE;
}

int gt_outbox_cancel(gt_outbox *outbox, gt_notify_kind kind, uint8_t sensor_id)
{
    if (outbox == NULL) {
        return 0;
    }
    /* Invariant: no waiting entry below slot_index matches. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        gt_outbox_entry *entry = &outbox->entries[slot_index];
        if (entry->state == GT_OUTBOX_WAITING && entry->msg.kind == kind
            && (!is_sensor_kind(kind) || entry->msg.sensor_id == sensor_id)) {
            memset(entry, 0, sizeof *entry);
            outbox->cancelled++;
            return 1;
        }
    }
    return 0;
}

/* 1 if a waiting entry may start now: its due time has come, or it is
 * more than the longest delay ahead (the wall clock stepped back). */
static int is_due(const gt_outbox_entry *entry, uint64_t wall_now_us)
{
    return entry->next_attempt_us <= wall_now_us
           || entry->next_attempt_us - wall_now_us > GT_OUTBOX_MAX_DELAY_US;
}

gt_outbox_event gt_outbox_begin(gt_outbox *outbox, uint64_t wall_now_us,
                                gt_outbox_entry *entry_out)
{
    if (outbox == NULL || entry_out == NULL) {
        return GT_OUTBOX_IDLE;
    }
    gt_outbox_entry *oldest_due = NULL;
    /* Invariant: oldest_due is the due waiting entry with the lowest id below
     * slot_index (NULL if none), and no entry below slot_index is in flight. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        gt_outbox_entry *entry = &outbox->entries[slot_index];
        if (entry->state == GT_OUTBOX_IN_FLIGHT) {
            return GT_OUTBOX_IDLE;   /* one send at a time */
        }
        if (entry->state == GT_OUTBOX_WAITING && is_due(entry, wall_now_us)
            && (oldest_due == NULL || entry->id < oldest_due->id)) {
            oldest_due = entry;
        }
    }
    if (oldest_due == NULL) {
        return GT_OUTBOX_IDLE;
    }
    uint64_t age_us = wall_now_us > oldest_due->created_us ? wall_now_us - oldest_due->created_us
                                                           : 0;
    if (age_us > GT_OUTBOX_GIVE_UP_US) {
        *entry_out = *oldest_due;
        memset(oldest_due, 0, sizeof *oldest_due);
        outbox->gave_up++;
        return GT_OUTBOX_EXPIRED;
    }
    oldest_due->state = GT_OUTBOX_IN_FLIGHT;
    oldest_due->attempts++;
    *entry_out = *oldest_due;
    return GT_OUTBOX_STARTED;
}

gt_outbox_event gt_outbox_finish(gt_outbox *outbox, uint32_t id, gt_outbox_result result,
                                 uint64_t wall_now_us, gt_outbox_entry *entry_out)
{
    if (outbox == NULL) {
        return GT_OUTBOX_UNKNOWN;
    }
    gt_outbox_entry *entry = NULL;
    /* Invariant: no in-flight entry below slot_index has this id. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX && entry == NULL; slot_index++) {
        gt_outbox_entry *candidate = &outbox->entries[slot_index];
        if (candidate->state == GT_OUTBOX_IN_FLIGHT && candidate->id == id) {
            entry = candidate;
        }
    }
    if (entry == NULL) {
        return GT_OUTBOX_UNKNOWN;
    }
    gt_outbox_event event;
    if (result == GT_OUTBOX_RESULT_RETRY) {
        entry->state = GT_OUTBOX_WAITING;
        entry->next_attempt_us = wall_now_us + gt_outbox_retry_delay_us(entry->attempts);
        outbox->retried++;
        event = GT_OUTBOX_RETRYING;
    } else if (result == GT_OUTBOX_RESULT_SENT) {
        outbox->sent++;
        event = GT_OUTBOX_SENT;
    } else {
        outbox->dropped++;
        event = GT_OUTBOX_DROPPED;
    }
    if (entry_out != NULL) {
        *entry_out = *entry;
    }
    if (event != GT_OUTBOX_RETRYING) {
        memset(entry, 0, sizeof *entry);
    }
    return event;
}

int gt_outbox_take_uncertain(gt_outbox *outbox, gt_outbox_entry *entry_out)
{
    if (outbox == NULL || entry_out == NULL) {
        return 0;
    }
    /* Invariant: no entry below slot_index is in flight. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        gt_outbox_entry *entry = &outbox->entries[slot_index];
        if (entry->state == GT_OUTBOX_IN_FLIGHT) {
            *entry_out = *entry;
            memset(entry, 0, sizeof *entry);
            outbox->uncertain++;
            return 1;
        }
    }
    return 0;
}
