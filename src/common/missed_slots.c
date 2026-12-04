/* The skipped-slot tracker (see missed_slots.h).
 *
 * Purpose: let a sensor loop turn every slot it skipped (failed read,
 * offline, sample_overrun) into one GAP message sent just before its next
 * good reading, so no skipped reading is lost from the log without a GAP
 * (PF-24, SoakTargets.md D4). The hub turns that GAP message into a GAP
 * record exactly as it does for a ring-overflow GAP.
 *
 * Pure logic, like sensor_health.c: the caller passes the times in, and
 * nothing is logged or sent from here. */
#include "missed_slots.h"

#include <stddef.h>

/* Nothing skipped yet. first_ms is only read while count > 0, but it is
 * zeroed too so the struct never holds a leftover value. */
void gt_missed_init(gt_missed_slots *missed)
{
    if (missed == NULL) {
        return;
    }
    missed->count = 0;
    missed->first_ms = 0;
}

/* Grow the count by `slots`, stopping at UINT32_MAX: the check is written
 * as "slots is more than the room left", because count + slots itself
 * would wrap round in 32-bit unsigned arithmetic before it could be
 * compared. The first add of a spell (count still 0) also records when
 * that spell began. */
void gt_missed_add(gt_missed_slots *missed, uint32_t slots, uint64_t first_slot_ms)
{
    if (missed == NULL || slots == 0) {
        return;
    }
    if (missed->count == 0) {
        missed->first_ms = (uint32_t)first_slot_ms;
    }
    uint32_t room_left = UINT32_MAX - missed->count;
    missed->count = slots > room_left ? UINT32_MAX : missed->count + slots;
}

/* Build the GAP for every pending slot, then start a new spell. *gap_out
 * is written only once we know there is a GAP to give, so a 0 return
 * leaves it exactly as it was. */
int gt_missed_take_gap(gt_missed_slots *missed, uint8_t sensor_id, uint32_t counter,
                       gt_msg *gap_out)
{
    if (missed == NULL || gap_out == NULL || missed->count == 0) {
        return 0;
    }
    gap_out->type = GT_MSG_GAP;
    gap_out->sensor_id = sensor_id;
    gap_out->counter = counter;
    gap_out->read_ms = missed->first_ms;
    gap_out->value = missed->count;
    gt_missed_init(missed);
    return 1;
}
