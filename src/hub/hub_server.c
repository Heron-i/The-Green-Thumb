/* The hub's rx loop (see hub_server.h).
 *
 * Purpose: serve every sensor connection on hub.sock from one poll() loop,
 * turn each message into a record for storage, and keep the hop-2 sender
 * moving, logging every event with its facts (DESIGN.md failure-mode
 * table, Hub rows). The decisions are made elsewhere: gt_ipc_frame_decode
 * checks the frame, gt_hub_accept judges the message, the sender queues
 * and sends. This file only moves bytes between them and reports.
 *
 * Linux model: hub.sock is AF_UNIX SOCK_SEQPACKET, so each recv() is one
 * whole message; reads use MSG_DONTWAIT, so a connection poll() reported
 * is drained without ever blocking. It is a server, so it makes its own
 * socket calls (accept, recv) and is tested over real sockets (PF-16).
 * The time comes from the real clocks: CLOCK_REALTIME stamps records,
 * CLOCK_MONOTONIC drives timeouts and the sender's backoff. */
#include "hub_server.h"

#include "gt_clock.h"
#include "hub_connections.h"
#include "hub_event_log.h"

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

/* Everything one run of the loop keeps. */
typedef struct {
    const gt_hub_serve_ctx *config;
    gt_hub_conn_table       table;   /* the open sensor connections */
} serve_state;

/* What reading one connection came to. An enum names a few int values. */
typedef enum {
    READ_GOT_MESSAGE,   /* one message was handled; there may be more */
    READ_EMPTY,         /* nothing waiting (EAGAIN) */
    READ_CLOSE          /* the sensor hung up or sent a bad frame */
} read_outcome;

/* What one pass of the loop came to: keep going, stop cleanly, or stop
 * because poll() itself failed. */
typedef enum {
    PASS_CONTINUE,      /* run another pass */
    PASS_STOPPED,       /* the stop pipe fired; everything was drained */
    PASS_POLL_FAILED    /* poll() failed with something other than EINTR */
} pass_outcome;

/* A sensor's first message on table.connections[keep_index] just arrived
 * (NEW_CLIENT): mark any older connection for the same sensor to close and
 * log one sensor_duplicate_client line for each (DESIGN.md Hub row: keep
 * the newest). They are closed after this pass. */
static void close_older_duplicates(serve_state *state, size_t keep_index)
{
    uint8_t sensor_id = state->table.connections[keep_index].sensor_id;
    size_t marked_count = gt_hub_conns_mark_older_duplicates(&state->table, keep_index);
    char fields[32];
    snprintf(fields, sizeof fields, "sensor=%s", gt_hub_sensor_name(sensor_id));
    /* Invariant: logged_count lines have been logged. */
    for (size_t logged_count = 0; logged_count < marked_count; logged_count++) {
        state->config->log(state->config->log_ctx, GT_LOG_WARN, "sensor_duplicate_client", fields);
    }
}

/* Log every GT_HUB_SENDER_EV_* bit in `events`, with the sender's current
 * stats for the lines that carry them (see hub_event_log.h). */
static void log_sender_events(const serve_state *state, unsigned events)
{
    gt_hub_send_stats stats;
    gt_hub_sender_stats(state->config->sender, &stats);
    gt_hub_log_sender_events(state->config, events, &stats);
}

/* True when recv() returned no message only because none was waiting
 * (EAGAIN / EWOULDBLOCK) or a signal cut it short (EINTR): the connection
 * is fine, and there is just nothing to read right now. `ssize_t` is a
 * signed size: recv() returns a byte count, or -1 on error. */
static bool recv_found_nothing(ssize_t received)
{
    if (received >= 0) {
        return false;
    }
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

/* Read and handle one message from connections[connection_index], without
 * waiting.
 * The buffer is one byte bigger than a message, so an oversized one shows
 * up as 17 instead of being cut to 16 (SEQPACKET cuts what doesn't fit).
 *   nothing waiting (EAGAIN, or a signal):  READ_EMPTY
 *   the sensor hung up (recv 0 / error):    sensor_disconnected, READ_CLOSE
 *   a bad frame (wrong length or fields):   ipc_bad_message, READ_CLOSE,
 *                                           so the sensor resyncs
 *   a message: gt_hub_accept judges it (its events are logged, and a new
 *   client closes older connections for the sensor), its record (if any)
 *   is pushed to the sender, and READ_GOT_MESSAGE is returned. */
static read_outcome read_one_message(serve_state *state, size_t connection_index)
{
    gt_hub_connection *connection = &state->table.connections[connection_index];
    uint8_t frame_buffer[GT_MSG_SIZE + 1];
    ssize_t received =
        recv(connection->socket_fd, frame_buffer, sizeof frame_buffer, MSG_DONTWAIT);
    if (recv_found_nothing(received)) {
        return READ_EMPTY;
    }
    gt_msg message;
    gt_status decoded = gt_ipc_frame_decode(frame_buffer, (long)received, &message);
    if (decoded != GT_OK) {
        gt_hub_log_frame_error(state->config, connection->sensor_id, decoded, (long)received);
        return READ_CLOSE;
    }

    const gt_hub_clock now = { .wall_us = gt_wall_us(), .mono_ms = gt_monotonic_ms() };
    gt_hub_result result;
    gt_status accepted =
        gt_hub_accept(state->config->hub, connection->connection_id, &message, &now, &result);
    if (accepted == GT_ERR_INVAL) {
        return READ_CLOSE;   /* can't happen: the frame decoded */
    }
    connection->sensor_id = message.sensor_id;
    gt_hub_log_hub_events(state->config, &result, &message);
    if (result.events & GT_HUB_EV_NEW_CLIENT) {
        close_older_duplicates(state, connection_index);
    }
    if (result.has_record) {
        unsigned sender_events = 0;
        gt_hub_sender_push(state->config->sender, &result.record, &sender_events);
        log_sender_events(state, sender_events);
    }
    return READ_GOT_MESSAGE;
}

/* Accept one sensor that is waiting on listen_fd (call only when poll()
 * says one is, so accept() can't block) and give it the next
 * connection_id. Its sensor is unknown until its first message. With the
 * table full the connection is closed at once and logged: the sensor's
 * client sees it close and retries with backoff. */
static void accept_sensor(serve_state *state, int listen_fd)
{
    int connection_fd = accept(listen_fd, NULL, NULL);
    if (connection_fd < 0) {
        return;
    }
    if (!gt_hub_conns_add(&state->table, connection_fd)) {
        close(connection_fd);
        state->config->log(state->config->log_ctx, GT_LOG_WARN, "sensor_refused",
                           "reason=too_many");
    }
}

/* The work every pass does whatever arrived: log each sensor that has just
 * gone quiet (sensor_timeout; the other sensor keeps running), then let
 * the sender connect, read seq_resume or send, and log what it reports. */
static void housekeeping(serve_state *state)
{
    uint64_t now_ms = gt_monotonic_ms();
    unsigned timed_out = gt_hub_check_timeouts(state->config->hub, now_ms);
    gt_hub_log_timeouts(state->config, timed_out);
    unsigned sender_events = 0;
    gt_hub_sender_pump(state->config->sender, now_ms, &sender_events);
    log_sender_events(state, sender_events);
}

/* True when a sensor is waiting in listen_fd's queue, so accept() won't
 * block. poll() with a 0 timeout only checks and returns at once. */
static bool listener_has_waiting(int listen_fd)
{
    struct pollfd listener = { .fd = listen_fd, .events = POLLIN, .revents = 0 };
    if (poll(&listener, 1, 0) != 1) {
        return false;
    }
    return (listener.revents & POLLIN) != 0;
}

/* Accept every sensor still waiting in the listen queue (one that connected
 * just before the stop). Stops early if accept fails or the table is full,
 * since trying again would not help. */
static void accept_waiting_sensors(serve_state *state, int listen_fd)
{
    /* Invariant: every sensor accepted so far is in connections[] (or refused). */
    while (listener_has_waiting(listen_fd)) {
        size_t count_before = state->table.count;
        accept_sensor(state, listen_fd);
        if (state->table.count == count_before) {
            break;   /* accept failed or the table is full: stop trying */
        }
    }
}

/* Read connections[connection_index] until nothing is waiting (READ_EMPTY)
 * or the connection closes, which marks it for close. A connection already
 * marked for close is left alone. */
static void drain_connection(serve_state *state, size_t connection_index)
{
    gt_hub_connection *connection = &state->table.connections[connection_index];
    /* Invariant: every message read so far on this connection was handled. */
    while (!connection->marked_for_close) {
        read_outcome result = read_one_message(state, connection_index);
        if (result == READ_EMPTY) {
            return;
        }
        if (result == READ_CLOSE) {
            connection->marked_for_close = true;   /* also ends the loop */
        }
    }
}

/* On stop, take everything the sensors already handed to the kernel:
 * first accept any sensor still waiting in the listen queue (one that
 * connected just before SIGTERM), then read every connection until it is
 * empty or closes, and pump the sender once more so queued records get a
 * last chance to go out. poll() with a 0 timeout only checks, so nothing
 * here waits. */
static void drain_on_stop(serve_state *state, int listen_fd)
{
    accept_waiting_sensors(state, listen_fd);
    /* Invariant: connections[0..connection_index-1] have nothing left to read. */
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        drain_connection(state, connection_index);
    }
    gt_hub_conns_remove_marked(&state->table);
    housekeeping(state);
}

/* Handle one message from each connection poll() marked readable (or hung
 * up). sensor_poll_entries[i] is poll()'s entry for connections[i]: the
 * table isn't reordered until gt_hub_conns_remove_marked at the end, so the
 * two stay lined up. One message per connection per pass keeps a chatty sensor from
 * starving the other; anything left is still readable on the next poll(). */
static void read_ready_sensors(serve_state *state, const struct pollfd *sensor_poll_entries)
{
    /* Invariant: connections[0..connection_index-1] were each served once
     * if ready. */
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        /* `short` is a small int: the type poll() uses for its event bits. */
        short returned_events = sensor_poll_entries[connection_index].revents;
        bool has_activity = (returned_events & (POLLIN | POLLHUP | POLLERR)) != 0;
        gt_hub_connection *connection = &state->table.connections[connection_index];
        if (!has_activity || connection->marked_for_close) {
            continue;   /* nothing to read, or already closing */
        }
        if (read_one_message(state, connection_index) == READ_CLOSE) {
            connection->marked_for_close = true;
        }
    }
    gt_hub_conns_remove_marked(&state->table);
}

/* True when the loop was given everything it needs: a config, plus the hub,
 * sender and log callback inside it (on_pass is optional, so it is not
 * checked). `bool` comes from <stdbool.h>: a type that holds only true or
 * false, clearer than an int used as 0/1. */
static bool serve_config_is_complete(const gt_hub_serve_ctx *config)
{
    if (config == NULL) {
        return false;
    }
    return config->hub != NULL && config->sender != NULL && config->log != NULL;
}

/* Fill in poll()'s list for this pass and return how many entries it has:
 * poll_list[0] is the listener, poll_list[1] the stop pipe, and
 * poll_list[2 + i] is connections[i]. An array passed to a function arrives
 * as a pointer to its first element, so the caller's array must hold
 * 2 + GT_HUB_MAX_SENSOR_CONNS. `nfds_t` is the unsigned count type poll()
 * takes for its list length. */
static nfds_t build_poll_list(const serve_state *state, int listen_fd, int stop_fd,
                              struct pollfd *poll_list)
{
    poll_list[0] = (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
    poll_list[1] = (struct pollfd){ .fd = stop_fd, .events = POLLIN, .revents = 0 };
    /* Invariant: poll_list[2..2+connection_index-1] match
     * connections[0..connection_index-1]. */
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        int socket_fd = state->table.connections[connection_index].socket_fd;
        poll_list[2 + connection_index] =
            (struct pollfd){ .fd = socket_fd, .events = POLLIN, .revents = 0 };
    }
    return (nfds_t)(2 + state->table.count);
}

/* The end of a normal pass, after the ready sensors were read: accept a new
 * sensor if the listener has one waiting, run the timeouts and the sender,
 * then call the optional per-pass hook (e.g. hub_main's heartbeat). */
static void finish_pass(serve_state *state, const struct pollfd *listener_entry, int listen_fd)
{
    if (listener_entry->revents & POLLIN) {
        accept_sensor(state, listen_fd);
    }
    housekeeping(state);
    if (state->config->on_pass != NULL) {
        state->config->on_pass(state->config->pass_ctx, gt_monotonic_ms());
    }
}

/* One pass of the loop. poll()'s list is rebuilt every pass (see
 * build_poll_list); its size is a constant, so it's a plain array, not a
 * VLA. poll() returns after GT_HUB_POLL_MS even if nothing happened, so the
 * timeouts and the sender still run. EINTR (a signal arrived) just ends the
 * pass early. The stop pipe is checked before anything else, so a stop is
 * never delayed by a busy sensor. */
static pass_outcome run_one_pass(serve_state *state, int listen_fd, int stop_fd)
{
    struct pollfd poll_list[2 + GT_HUB_MAX_SENSOR_CONNS];
    nfds_t poll_entry_count = build_poll_list(state, listen_fd, stop_fd, poll_list);
    int ready_count = poll(poll_list, poll_entry_count, GT_HUB_POLL_MS);
    if (ready_count < 0) {
        return errno == EINTR ? PASS_CONTINUE : PASS_POLL_FAILED;
    }
    if (poll_list[1].revents & POLLIN) {
        drain_on_stop(state, listen_fd);
        return PASS_STOPPED;
    }
    read_ready_sensors(state, &poll_list[2]);
    finish_pass(state, &poll_list[0], listen_fd);
    return PASS_CONTINUE;
}

/* The loop (see hub_server.h): run passes until one says stop, then close
 * every sensor connection. */
gt_status gt_hub_serve(const gt_hub_serve_ctx *config, int listen_fd, int stop_fd)
{
    if (!serve_config_is_complete(config) || listen_fd < 0 || stop_fd < 0) {
        return GT_ERR_INVAL;
    }
    /* A designated initializer: the field named here gets this value, and
     * every field not named (the table) is set to zero until
     * gt_hub_conns_init sets it up. */
    serve_state state = { .config = config };
    gt_hub_conns_init(&state.table);

    pass_outcome outcome = PASS_CONTINUE;
    /* Invariant: every message read so far has been judged, logged and
     * (if it made a record) pushed to the sender. */
    while (outcome == PASS_CONTINUE) {
        outcome = run_one_pass(&state, listen_fd, stop_fd);
    }

    gt_hub_conns_close_all(&state.table);
    return outcome == PASS_POLL_FAILED ? GT_ERR_IO : GT_OK;
}
