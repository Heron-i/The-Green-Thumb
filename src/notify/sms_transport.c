/* The curl transport (see sms_transport.h).
 *
 * Purpose: join the two halves of a real send: sms_curl.c writes curl's
 * options for the text, sms_spawn.c runs curl with them on its standard
 * input and watches it. Nothing here decides anything. */
#include "sms_transport.h"

#include <stddef.h>
#include <string.h>

void gt_sms_curl_transport_init(gt_sms_curl_transport *transport, const gt_sms_config *config)
{
    if (transport == NULL || config == NULL) {
        return;
    }
    memset(transport, 0, sizeof *transport);
    transport->config = *config;
    transport->child.stdout_fd = -1;
    transport->argv = gt_sms_curl_argv();
    transport->kill_after_us = GT_SMS_KILL_AFTER_US;
}

static gt_status curl_start(void *ctx, const char *body, uint64_t mono_now_us)
{
    gt_sms_curl_transport *transport = ctx;
    char options[GT_SMS_CONFIG_TEXT_MAX];
    size_t options_len = 0;
    gt_status status = gt_sms_curl_config(&transport->config, body, options, sizeof options,
                                          &options_len);
    if (status != GT_OK) {
        return GT_ERR_INVAL;   /* this text can never be sent */
    }
    status = gt_sms_spawn_start(&transport->child, transport->argv, options, options_len,
                                mono_now_us, transport->kill_after_us);
    return status == GT_OK ? GT_OK : GT_ERR_IO;
}

static int curl_poll(void *ctx, uint64_t mono_now_us, gt_sms_outcome *outcome_out)
{
    gt_sms_curl_transport *transport = ctx;
    return gt_sms_spawn_poll(&transport->child, mono_now_us, outcome_out);
}

static void curl_cancel(void *ctx)
{
    gt_sms_curl_transport *transport = ctx;
    gt_sms_spawn_cancel(&transport->child);
}

const gt_sms_transport_ops *gt_sms_curl_transport_ops(void)
{
    static const gt_sms_transport_ops ops = {
        .start = curl_start, .poll = curl_poll, .cancel = curl_cancel,
    };
    return &ops;
}
