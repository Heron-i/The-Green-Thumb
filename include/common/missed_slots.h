#ifndef MISSED_SLOTS_H
#define MISSED_SLOTS_H

#include <stdint.h>
#include "ipc.h"

/* Skipped-slot tracker for one sensor process (PF-24; DESIGN.md failure-
 * mode table, Sensor rows; SoakTargets.md D4).
 *
 * A sensor loop skips a slot when the read fails, when the sensor is
 * offline or not open yet, or when a late tick jumps over slots
 * (sample_overrun). Each skipped slot is a reading that will never exist,
 * so it must still show in the log as a GAP. The loop adds every skipped
 * slot here; just before its next good reading it takes one GAP message
 * covering all of them, sends it, and moves its counter past them. So the
 * counter counts slots, and "counter = DATA + GAP readings" holds exactly.
 *
 * Pure logic, like sensor_health.h: no clock, no sockets, no logging.
 * Used by the light and soil processes, so it lives in common/. */

typedef struct {
    uint32_t count;      /* slots skipped since the last GAP was taken */
    uint32_t first_ms;   /* when the first of them was due: monotonic ms cut
                          * to 32 bits, like gt_msg.read_ms; valid only
                          * while count > 0 */
} gt_missed_slots;

/* Start with nothing missed. NULL is a no-op. */
void gt_missed_init(gt_missed_slots *missed);

/* Add `slots` skipped slots, the first of which was due at first_slot_ms
 * (monotonic ms; cut to 32 bits here). Only the first add after a take
 * sets first_ms: later adds only grow the count. The count stops at
 * UINT32_MAX instead of wrapping back to a small number. Adding 0 slots,
 * or a NULL tracker, changes nothing. */
void gt_missed_add(gt_missed_slots *missed, uint32_t slots, uint64_t first_slot_ms);

/* If any slots are pending, fill *gap_out with the GAP message that
 * covers them: {GAP, sensor_id, counter, read_ms = first_ms, value =
 * count}, where `counter` is the counter the first skipped slot gets (the
 * loop's next counter). Then clear the tracker and return 1. The caller
 * sends the GAP and moves its counter on by gap_out->value. Returns 0 and
 * leaves *gap_out untouched when nothing is pending or an argument is
 * NULL. */
int  gt_missed_take_gap(gt_missed_slots *missed, uint8_t sensor_id, uint32_t counter,
                        gt_msg *gap_out);

#endif
