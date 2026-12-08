#ifndef SMS_TRANSPORT_H
#define SMS_TRANSPORT_H

#include <stdint.h>
#include "ipc.h"
#include "sms_config.h"
#include "sms_curl.h"
#include "sms_spawn.h"

/* The seam between "send this text" and how it is sent, the same idea as
 * gt_file_ops (storage_io.h): plant_notify sends through curl
 * (gt_sms_curl_transport below), tests through tests/fake_sms.h. One send
 * at a time: start it, then poll until it reports how it ended.
 *
 *   start   begin sending `body` to the configured phone; never waits.
 *           GT_OK, GT_ERR_INVAL (a body that can't be sent: it will never
 *           work) or GT_ERR_IO (couldn't start: may work later).
 *   poll    1 once the send has ended, with *outcome_out filled in; 0
 *           while it is still going. Never waits.
 *   cancel  stop a send at once (shutting down). */
typedef struct {
    gt_status (*start)(void *ctx, const char *body, uint64_t mono_now_us);
    int       (*poll)(void *ctx, uint64_t mono_now_us, gt_sms_outcome *outcome_out);
    void      (*cancel)(void *ctx);
} gt_sms_transport_ops;

/* The real transport: curl in a child process (sms_curl.h, sms_spawn.h). */
typedef struct {
    gt_sms_config config;
    gt_sms_child  child;
    char *const  *argv;           /* gt_sms_curl_argv(); tests may point it elsewhere */
    uint64_t      kill_after_us;  /* GT_SMS_KILL_AFTER_US */
} gt_sms_curl_transport;

/* Set up `transport` to send with `config` (copied in). NULL args: no-op. */
void gt_sms_curl_transport_init(gt_sms_curl_transport *transport, const gt_sms_config *config);

/* The ops that drive a gt_sms_curl_transport (pass the transport as ctx). */
const gt_sms_transport_ops *gt_sms_curl_transport_ops(void);

#endif
