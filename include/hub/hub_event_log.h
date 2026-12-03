#ifndef HUB_EVENT_LOG_H
#define HUB_EVENT_LOG_H

#include <stddef.h>
#include <stdint.h>

#include "hub.h"
#include "hub_sender.h"
#include "hub_server.h"
#include "ipc.h"

/* hub_event_log: turns what the hub's rx loop (hub_server.c) learned into
 * log lines, each with its key=value facts (DESIGN.md failure-mode table,
 * Hub rows). The loop decides; this module only formats and calls
 * config->log. It makes no system call and reads no clock, so it is tested
 * on the dev machine with a fake log callback (tests/hub/test_hub_event_log.c).
 *
 * Every function takes the loop's gt_hub_serve_ctx and uses its log and
 * log_ctx fields; gt_hub_log_sender_report also reads the sender's stats. */

/* The name a sensor_id is logged as: "light", "soil", or "unknown". */
const char *gt_hub_sensor_name(uint8_t sensor_id);

/* Log every GT_HUB_EV_* bit in result->events, one line each, lowest bit
 * first, with the facts for that event (expected and got counters, the
 * restart's two times, ...). Unknown bits are skipped. */
void gt_hub_log_hub_events(const gt_hub_serve_ctx *config, const gt_hub_result *result,
                           const gt_msg *message);

/* Log every GT_HUB_SENDER_EV_* bit in `events`, one line each, lowest bit
 * first. seq_resume carries next_seq=<stats->resume_seq>, hub_queue_full
 * refused=<stats->refused>, a bad reply peer=storage; the others carry no
 * fields (NULL). The caller reads the stats with gt_hub_sender_stats. */
void gt_hub_log_sender_events(const gt_hub_serve_ctx *config, unsigned events,
                              const gt_hub_send_stats *stats);

/* gt_hub_log_sender_events with the stats read from config->sender now:
 * what the rx loop calls after every push and pump. */
void gt_hub_log_sender_report(const gt_hub_serve_ctx *config, unsigned events);

/* Log marked_count sensor_duplicate_client lines for sensor_id: one per
 * older connection gt_hub_conns_mark_older_duplicates marked to close. */
void gt_hub_log_duplicate_clients(const gt_hub_serve_ctx *config, uint8_t sensor_id,
                                  size_t marked_count);

/* Log one sensor_timeout line for each sensor whose bit (1u << sensor_id)
 * is set in `timed_out`, the mask gt_hub_check_timeouts returns. */
void gt_hub_log_timeouts(const gt_hub_serve_ctx *config, unsigned timed_out);

/* Log why a frame from a sensor's connection was not decoded:
 * decode_status GT_ERR_IO means the sensor hung up (sensor_disconnected,
 * INFO); anything else is a malformed frame (ipc_bad_message, WARN).
 * received_len is what recv() returned (`long` holds -1 for an error). */
void gt_hub_log_frame_error(const gt_hub_serve_ctx *config, uint8_t sensor_id,
                            gt_status decode_status, long received_len);

#endif
