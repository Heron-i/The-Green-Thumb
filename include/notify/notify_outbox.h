#ifndef NOTIFY_OUTBOX_H
#define NOTIFY_OUTBOX_H

#include <stdint.h>
#include "ipc.h"
#include "notify_msg.h"

/* The queue of texts waiting to go out, with retries.
 *
 * The notification policy decides a text should be sent; the outbox holds
 * it until the SMS provider has taken it. Texts go out one at a time, the
 * oldest due first. A failed send that may work later (network down,
 * provider busy) is tried again after 1, 5, 15 and 60 minutes, then every
 * hour; a text more than 24 h old is given up rather than sent late. A
 * text the provider refuses outright (bad number, bad credentials) is
 * dropped at once.
 *
 * At most once: a text is marked in flight before the send starts and the
 * outbox is saved (notify_state.h). If the process dies mid-send, the text
 * may or may not have reached the phone; on restart it is reported as
 * uncertain and dropped, never sent twice.
 *
 * Pure logic, like notify_policy.h: the caller passes the wall-clock time
 * in (wall time, because entries are saved and must keep their age across
 * a restart). A wall clock that steps backwards never holds a retry for
 * more than the longest retry delay. No malloc, no files. */

#define GT_OUTBOX_MAX          16u
#define GT_OUTBOX_GIVE_UP_US   (24ull * 3600u * 1000000u)   /* 24 h after it was queued */
#define GT_OUTBOX_MAX_DELAY_US (60ull * 60u * 1000000u)     /* longest retry delay */

/* What one outbox slot holds. The values are saved to disk, so they are
 * pinned. */
typedef enum {
    GT_OUTBOX_FREE = 0,
    GT_OUTBOX_WAITING = 1,       /* queued, or waiting for a retry */
    GT_OUTBOX_IN_FLIGHT = 2      /* a send has started */
} gt_outbox_slot_state;

typedef struct {
    uint8_t       state;            /* a gt_outbox_slot_state */
    uint32_t      id;               /* 1, 2, 3, ... in queue order: names it in the log */
    uint32_t      attempts;         /* sends started so far */
    uint64_t      created_us;       /* wall time it was queued */
    uint64_t      next_attempt_us;  /* wall time it is due */
    gt_notify_msg msg;
} gt_outbox_entry;

/* How a send ended (the SMS transport sorts provider answers into these). */
typedef enum {
    GT_OUTBOX_RESULT_SENT = 0,      /* the provider took it */
    GT_OUTBOX_RESULT_PERMANENT,     /* refused; trying again won't help */
    GT_OUTBOX_RESULT_RETRY          /* failed; may work later */
} gt_outbox_result;

/* What a call did, for the log. */
typedef enum {
    GT_OUTBOX_IDLE = 0,     /* begin: nothing due, or a send is already in flight */
    GT_OUTBOX_STARTED,      /* begin: the entry is in flight now; send it */
    GT_OUTBOX_EXPIRED,      /* begin: the entry was over 24 h old: given up, removed */
    GT_OUTBOX_SENT,         /* finish: sent, removed */
    GT_OUTBOX_DROPPED,      /* finish: permanent failure, removed */
    GT_OUTBOX_RETRYING,     /* finish: will be tried again at next_attempt_us */
    GT_OUTBOX_UNKNOWN       /* finish: no send with that id is in flight */
} gt_outbox_event;

/* The outbox: public, no malloc, like gt_analysis. entries and next_id are
 * saved across restarts; the totals are this run's. */
typedef struct {
    gt_outbox_entry entries[GT_OUTBOX_MAX];
    uint32_t        next_id;
    uint32_t        queued, sent, dropped, gave_up, retried, cancelled, refused_full, uncertain;
} gt_outbox;

/* Empty the outbox; ids start at 1. NULL is a no-op. */
void gt_outbox_init(gt_outbox *outbox);

/* Queue `msg`, due at once. *id_out (if not NULL) gets its id.
 *   GT_OK         queued
 *   GT_ERR_FULL   all GT_OUTBOX_MAX slots taken: not queued (counted)
 *   GT_ERR_INVAL  NULL outbox or msg, or msg->kind out of range */
gt_status gt_outbox_add(gt_outbox *outbox, const gt_notify_msg *msg, uint64_t wall_now_us,
                        uint32_t *id_out);

/* Drop a waiting text of `kind` (for the sensor kinds, only from
 * `sensor_id`): the policy's CANCEL. Returns 1 if one was dropped, so the
 * user never got it; 0 if there was none, or it is already in flight (it
 * may reach the phone). */
int gt_outbox_cancel(gt_outbox *outbox, gt_notify_kind kind, uint8_t sensor_id);

/* Start the next send: the waiting entry with the lowest id whose
 * next_attempt_us has come. Returns
 *   IDLE      nothing to do (*entry_out untouched)
 *   STARTED   the entry is now in flight, attempts counted; *entry_out is a
 *             copy to send. Save the outbox before sending.
 *   EXPIRED   that entry was queued over GT_OUTBOX_GIVE_UP_US ago: removed,
 *             *entry_out is a copy for the log. Call begin again.
 * Nothing starts while another send is in flight. NULL args are IDLE. */
gt_outbox_event gt_outbox_begin(gt_outbox *outbox, uint64_t wall_now_us,
                                gt_outbox_entry *entry_out);

/* The send of entry `id` ended with `result`. Returns SENT or DROPPED (the
 * entry is removed), RETRYING (it waits gt_outbox_retry_delay_us(attempts)
 * from wall_now_us), or UNKNOWN (no send with that id in flight; nothing
 * changed). *entry_out (if not NULL) gets a copy of the entry as it now is. */
gt_outbox_event gt_outbox_finish(gt_outbox *outbox, uint32_t id, gt_outbox_result result,
                                 uint64_t wall_now_us, gt_outbox_entry *entry_out);

/* After loading a saved outbox: remove one entry left in flight by a
 * crash, copying it to *entry_out for the log (sms_uncertain). Returns 1 if
 * one was removed (call again), 0 when none are left. */
int gt_outbox_take_uncertain(gt_outbox *outbox, gt_outbox_entry *entry_out);

/* The wait after `attempts` failed sends: 1, 5, 15, 60 min, then 60 min. */
uint64_t gt_outbox_retry_delay_us(uint32_t attempts);

/* Entries not free. */
uint32_t gt_outbox_count(const gt_outbox *outbox);

#endif
