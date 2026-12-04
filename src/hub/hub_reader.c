/* Reading one sensor message (see hub_reader.h): receive and decode the
 * frame, have gt_hub_accept judge it, log what happened, mark older
 * duplicate connections and push the record to the sender. With a state
 * file, the hub's per-sensor state is saved after each message (step 2).
 * hub.sock is SOCK_SEQPACKET, so each recv() is one whole message. */
#include "hub_reader.h"

#include "gt_clock.h"
#include "hub_event_log.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/socket.h>

/* Mark older connections for this sensor to close (keep the newest) and
 * log sensor_duplicate_client for each. */
static void close_older_duplicates(const gt_hub_serve_ctx *config, gt_hub_conn_table *table,
                                   size_t keep_index)
{
    uint8_t sensor_id = table->connections[keep_index].sensor_id;
    size_t marked_count = gt_hub_conns_mark_older_duplicates(table, keep_index);
    gt_hub_log_duplicate_clients(config, sensor_id, marked_count);
}

/* True when recv() got nothing only because nothing was waiting or a
 * signal interrupted it. `ssize_t` is a signed size: a byte count or -1. */
static bool recv_found_nothing(ssize_t received)
{
    if (received >= 0) {
        return false;
    }
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

/* Receive and decode one frame without waiting. The buffer has one spare
 * byte so an oversized frame shows up as 17 bytes instead of being cut. */
static gt_hub_read_outcome receive_frame(const gt_hub_serve_ctx *config,
                                         const gt_hub_connection *connection, gt_msg *message)
{
    uint8_t frame_buffer[GT_MSG_SIZE + 1];
    ssize_t received =
        recv(connection->socket_fd, frame_buffer, sizeof frame_buffer, MSG_DONTWAIT);
    if (recv_found_nothing(received)) {
        return GT_HUB_READ_EMPTY;
    }
    gt_status decode_status = gt_ipc_frame_decode(frame_buffer, (long)received, message);
    if (decode_status != GT_OK) {
        gt_hub_log_frame_error(config, connection->sensor_id, decode_status, (long)received);
        return GT_HUB_READ_CLOSE;
    }
    return GT_HUB_READ_GOT_MESSAGE;
}

/* Save the hub's per-sensor state to the state file, if there is one
 * (step 2: a restarted hub loads it). Called after every accepted message,
 * before the sender is pumped, so the saved counter never runs ahead of
 * what could have reached storage. A failed save costs no data: it logs
 * hub_state_write_error once for the failing spell, and a later success
 * ends the spell. */
static void save_state(const gt_hub_serve_ctx *config)
{
    gt_hub_state_file *state_file = config->state_file;
    if (state_file == NULL) {
        return;
    }
    gt_hub_state state;
    gt_status status = gt_hub_save_state(config->hub, &state);
    if (status == GT_OK) {
        status = gt_hub_state_write(state_file->path, &state);
    }
    if (status == GT_OK) {
        state_file->write_failing = 0;
        return;
    }
    if (!state_file->write_failing) {
        char fields[32];
        snprintf(fields, sizeof fields, "errno=%d", errno);
        config->log(config->log_ctx, GT_LOG_WARN, "hub_state_write_error", fields);
        state_file->write_failing = 1;
    }
}

/* Judge a decoded message, log its events, close older duplicates for a
 * new client and push to the sender its jump GAP (if any), then its
 * record (if any). */
static gt_hub_read_outcome handle_message(const gt_hub_serve_ctx *config,
                                          gt_hub_conn_table *table, size_t connection_index,
                                          const gt_msg *message)
{
    gt_hub_connection *connection = &table->connections[connection_index];
    const gt_hub_clock now = { .wall_us = gt_wall_us(), .mono_ms = gt_monotonic_ms() };
    gt_hub_result accept_result;
    gt_status accept_status =
        gt_hub_accept(config->hub, connection->connection_id, message, &now, &accept_result);
    if (accept_status == GT_ERR_INVAL) {
        return GT_HUB_READ_CLOSE;
    }
    connection->sensor_id = message->sensor_id;
    save_state(config);   /* even a rejected reading moved the counter */
    gt_hub_log_hub_events(config, &accept_result, message);
    if (accept_result.events & GT_HUB_EV_NEW_CLIENT) {
        close_older_duplicates(config, table, connection_index);
    }
    /* A jump's GAP goes first, so seq order matches counter order (PF-26). */
    if (accept_result.has_jump_gap) {
        unsigned sender_events = 0;
        gt_hub_sender_push(config->sender, &accept_result.jump_gap, &sender_events);
        gt_hub_log_sender_report(config, sender_events);
    }
    if (accept_result.has_record) {
        unsigned sender_events = 0;
        gt_hub_sender_push(config->sender, &accept_result.record, &sender_events);
        gt_hub_log_sender_report(config, sender_events);
    }
    return GT_HUB_READ_GOT_MESSAGE;
}

/* Read and handle one message from a connection, without waiting. */
gt_hub_read_outcome gt_hub_read_message(const gt_hub_serve_ctx *config, gt_hub_conn_table *table,
                                        size_t connection_index)
{
    gt_msg message;
    gt_hub_read_outcome outcome =
        receive_frame(config, &table->connections[connection_index], &message);
    if (outcome != GT_HUB_READ_GOT_MESSAGE) {
        return outcome;
    }
    return handle_message(config, table, connection_index, &message);
}
