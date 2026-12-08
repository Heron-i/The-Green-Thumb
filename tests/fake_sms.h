#ifndef FAKE_SMS_H
#define FAKE_SMS_H

/* Fake gt_sms_transport_ops for the notifier tests: a phone that keeps
 * every text it was sent and answers as the test scripted, with no curl
 * and no network.
 *
 * A test declares a fake_sms, calls fake_sms_ops(&sms) (which zeroes it)
 * and passes the ops with &sms as ctx. Each send:
 *   start  refused with start_status if that is set (the body is not
 *          kept); otherwise the body is kept in bodies[] and the send is
 *          running.
 *   poll   says "still going" polls_before_done times, then ends with
 *          answers[n] for the nth send started (counting from 0), or a
 *          plain success (exit 0, HTTP 201) past answer_count.
 *   cancel ends a running send with no answer.
 * bad_calls counts misuse a correct notifier never makes: a start while a
 * send is running. Header-only (static inline), like fake_file.h. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ipc.h"
#include "notify_msg.h"
#include "sms_curl.h"
#include "sms_transport.h"

#define FAKE_SMS_MAX 16

typedef struct {
    /* script */
    gt_status      start_status;                 /* GT_OK: starts work */
    gt_sms_outcome answers[FAKE_SMS_MAX];
    size_t         answer_count;
    uint32_t       polls_before_done;
    /* what happened */
    char           bodies[FAKE_SMS_MAX][GT_NOTIFY_SMS_MAX + 1u];
    size_t         sent_count;                   /* sends started (bodies kept) */
    int            start_calls, poll_calls, cancel_calls, bad_calls;
    int            running;
    uint32_t       polls_this_send;
} fake_sms;

static inline gt_status fake_sms_start(void *ctx, const char *body, uint64_t mono_now_us)
{
    fake_sms *sms = ctx;
    (void)mono_now_us;
    sms->start_calls++;
    if (sms->running) {
        sms->bad_calls++;
        return GT_ERR_IO;
    }
    if (sms->start_status != GT_OK) {
        return sms->start_status;
    }
    if (sms->sent_count < FAKE_SMS_MAX) {
        strncpy(sms->bodies[sms->sent_count], body, GT_NOTIFY_SMS_MAX);
        sms->bodies[sms->sent_count][GT_NOTIFY_SMS_MAX] = '\0';
    }
    sms->sent_count++;
    sms->running = 1;
    sms->polls_this_send = 0;
    return GT_OK;
}

static inline int fake_sms_poll(void *ctx, uint64_t mono_now_us, gt_sms_outcome *outcome_out)
{
    fake_sms *sms = ctx;
    (void)mono_now_us;
    sms->poll_calls++;
    if (!sms->running) {
        return 0;
    }
    if (sms->polls_this_send < sms->polls_before_done) {
        sms->polls_this_send++;
        return 0;
    }
    size_t send_index = sms->sent_count - 1u;
    gt_sms_outcome success = { .exited = 1, .exit_code = 0, .http_code = 201 };
    *outcome_out = send_index < sms->answer_count ? sms->answers[send_index] : success;
    sms->running = 0;
    return 1;
}

static inline void fake_sms_cancel(void *ctx)
{
    fake_sms *sms = ctx;
    sms->cancel_calls++;
    sms->running = 0;
}

/* Reset `sms` and return the ops that route every call to it. */
static inline const gt_sms_transport_ops *fake_sms_ops(fake_sms *sms)
{
    static const gt_sms_transport_ops ops = {
        .start = fake_sms_start, .poll = fake_sms_poll, .cancel = fake_sms_cancel,
    };
    memset(sms, 0, sizeof *sms);
    return &ops;
}

/* How many kept bodies contain `text`. */
static inline unsigned fake_sms_count(const fake_sms *sms, const char *text)
{
    unsigned count = 0;
    size_t kept = sms->sent_count < FAKE_SMS_MAX ? sms->sent_count : FAKE_SMS_MAX;
    /* Invariant: count = bodies below body_index that contain text. */
    for (size_t body_index = 0; body_index < kept; body_index++) {
        if (strstr(sms->bodies[body_index], text) != NULL) {
            count++;
        }
    }
    return count;
}

#endif
