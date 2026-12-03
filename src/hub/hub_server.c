/* The hub's rx loop (see hub_server.h): one poll() loop serves every
 * sensor connection on hub.sock and keeps the sender moving. hub_reader.c
 * handles each message, hub_event_log.c writes the log lines, and
 * hub_connections.c keeps the connection table. */
#include "hub_server.h"

#include "gt_clock.h"
#include "hub_connections.h"
#include "hub_event_log.h"
#include "hub_reader.h"

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <unistd.h>

/* Everything one run of the loop keeps. */
typedef struct {
    const gt_hub_serve_ctx *config;
    gt_hub_conn_table       table;
} serve_state;

/* What one pass of the loop came to. */
typedef enum {
    PASS_CONTINUE,
    PASS_STOPPED,       /* stop pipe fired; everything drained */
    PASS_POLL_FAILED    /* poll() failed, not by EINTR */
} pass_outcome;

/* Where each fd sits in poll()'s list. */
enum {
    POLL_SLOT_LISTENER     = 0,
    POLL_SLOT_STOP         = 1,
    POLL_SLOT_FIRST_SENSOR = 2
};

/* Log the sender's events with its current stats. */
static void log_sender_events(const serve_state *state, unsigned events)
{
    gt_hub_send_stats stats;
    gt_hub_sender_stats(state->config->sender, &stats);
    gt_hub_log_sender_events(state->config, events, &stats);
}

/* Accept one waiting sensor. With the table full it is closed and logged;
 * the sensor retries with backoff. */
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

/* Every pass: log sensors that just went quiet, then pump the sender. */
static void housekeeping(serve_state *state)
{
    uint64_t now_ms = gt_monotonic_ms();
    unsigned timed_out = gt_hub_check_timeouts(state->config->hub, now_ms);
    gt_hub_log_timeouts(state->config, timed_out);
    unsigned sender_events = 0;
    gt_hub_sender_pump(state->config->sender, now_ms, &sender_events);
    log_sender_events(state, sender_events);
}

/* True when a sensor is waiting to be accepted (poll with 0 = check only). */
static bool listener_has_waiting(int listen_fd)
{
    struct pollfd listener = { .fd = listen_fd, .events = POLLIN, .revents = 0 };
    if (poll(&listener, 1, 0) != 1) {
        return false;
    }
    return (listener.revents & POLLIN) != 0;
}

/* Accept every sensor still waiting; stop if one can't be added. */
static void accept_waiting_sensors(serve_state *state, int listen_fd)
{
    /* Invariant: every sensor accepted so far is in the table (or refused). */
    while (listener_has_waiting(listen_fd)) {
        size_t count_before = state->table.count;
        accept_sensor(state, listen_fd);
        if (state->table.count == count_before) {
            break;
        }
    }
}

/* Read a connection until it is empty or closes (then mark it). */
static void drain_connection(serve_state *state, size_t connection_index)
{
    gt_hub_connection *connection = &state->table.connections[connection_index];
    /* Invariant: every message read so far on this connection was handled. */
    while (!connection->marked_for_close) {
        gt_hub_read_outcome outcome =
            gt_hub_read_message(state->config, &state->table, connection_index);
        if (outcome == GT_HUB_READ_EMPTY) {
            return;
        }
        if (outcome == GT_HUB_READ_CLOSE) {
            connection->marked_for_close = true;
        }
    }
}

/* On stop: accept late sensors, read everything already sent, and pump
 * the sender one last time. Nothing here waits. */
static void drain_on_stop(serve_state *state, int listen_fd)
{
    accept_waiting_sensors(state, listen_fd);
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        drain_connection(state, connection_index);
    }
    gt_hub_conns_remove_marked(&state->table);
    housekeeping(state);
}

/* Read one message from each ready connection, so a busy sensor can't
 * starve the other. sensor_poll_entries[i] matches connections[i] until the
 * marked ones are removed at the end. */
static void read_ready_sensors(serve_state *state, const struct pollfd *sensor_poll_entries)
{
    /* Invariant: connections[0..connection_index-1] were each served once if ready. */
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        short returned_events = sensor_poll_entries[connection_index].revents;
        bool has_activity = (returned_events & (POLLIN | POLLHUP | POLLERR)) != 0;
        gt_hub_connection *connection = &state->table.connections[connection_index];
        if (!has_activity || connection->marked_for_close) {
            continue;
        }
        if (gt_hub_read_message(state->config, &state->table, connection_index) ==
            GT_HUB_READ_CLOSE) {
            connection->marked_for_close = true;
        }
    }
    gt_hub_conns_remove_marked(&state->table);
}

/* True when config has a hub, a sender and a log callback (on_pass is
 * optional). */
static bool serve_config_is_complete(const gt_hub_serve_ctx *config)
{
    if (config == NULL) {
        return false;
    }
    return config->hub != NULL && config->sender != NULL && config->log != NULL;
}

/* Fill poll()'s list (listener, stop pipe, then each connection) and return
 * its length. `nfds_t` is the count type poll() takes. */
static nfds_t build_poll_list(const serve_state *state, int listen_fd, int stop_fd,
                              struct pollfd *poll_list)
{
    poll_list[POLL_SLOT_LISTENER] =
        (struct pollfd){ .fd = listen_fd, .events = POLLIN, .revents = 0 };
    poll_list[POLL_SLOT_STOP] =
        (struct pollfd){ .fd = stop_fd, .events = POLLIN, .revents = 0 };
    for (size_t connection_index = 0; connection_index < state->table.count;
         connection_index++) {
        int socket_fd = state->table.connections[connection_index].socket_fd;
        poll_list[POLL_SLOT_FIRST_SENSOR + connection_index] =
            (struct pollfd){ .fd = socket_fd, .events = POLLIN, .revents = 0 };
    }
    return (nfds_t)(POLL_SLOT_FIRST_SENSOR + state->table.count);
}

/* End of a normal pass: accept a new sensor if one is waiting, run
 * housekeeping, then the optional per-pass hook. */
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

/* One pass: poll() waits at most GT_HUB_POLL_MS. The stop pipe is checked
 * first so a busy sensor can't delay a stop. */
static pass_outcome run_one_pass(serve_state *state, int listen_fd, int stop_fd)
{
    struct pollfd poll_list[POLL_SLOT_FIRST_SENSOR + GT_HUB_MAX_SENSOR_CONNS];
    nfds_t poll_entry_count = build_poll_list(state, listen_fd, stop_fd, poll_list);
    int ready_count = poll(poll_list, poll_entry_count, GT_HUB_POLL_MS);
    if (ready_count < 0) {
        return errno == EINTR ? PASS_CONTINUE : PASS_POLL_FAILED;
    }
    if (poll_list[POLL_SLOT_STOP].revents & POLLIN) {
        drain_on_stop(state, listen_fd);
        return PASS_STOPPED;
    }
    read_ready_sensors(state, &poll_list[POLL_SLOT_FIRST_SENSOR]);
    finish_pass(state, &poll_list[POLL_SLOT_LISTENER], listen_fd);
    return PASS_CONTINUE;
}

/* Run passes until a stop, then close every sensor connection. */
gt_status gt_hub_serve(const gt_hub_serve_ctx *config, int listen_fd, int stop_fd)
{
    if (!serve_config_is_complete(config) || listen_fd < 0 || stop_fd < 0) {
        return GT_ERR_INVAL;
    }
    serve_state state = { .config = config };
    gt_hub_conns_init(&state.table);

    pass_outcome outcome = PASS_CONTINUE;
    /* Invariant: every message read so far was judged, logged and pushed. */
    while (outcome == PASS_CONTINUE) {
        outcome = run_one_pass(&state, listen_fd, stop_fd);
    }

    gt_hub_conns_close_all(&state.table);
    return outcome == PASS_POLL_FAILED ? GT_ERR_IO : GT_OK;
}
