/* The hub rx loop's sensor connection table (see hub_connections.h).
 *
 * Purpose: keep the list of open sensor connections in one place, so the
 * loop (hub_server.c) only accepts, polls and reads. The table numbers
 * each connection, finds the older duplicates of a sensor and closes the
 * connections marked during a pass. Its only system call is close(). */
#include "hub_connections.h"

#include <unistd.h>

/* An empty table whose first connection will get connection_id 1. */
void gt_hub_conns_init(gt_hub_conn_table *table)
{
    table->count = 0;
    table->next_connection_id = 1;
}

/* Add socket_fd with the next connection_id; false when the table is full
 * (the caller then closes it and logs sensor_refused). */
bool gt_hub_conns_add(gt_hub_conn_table *table, int socket_fd)
{
    if (table->count == GT_HUB_MAX_SENSOR_CONNS) {
        return false;
    }
    gt_hub_connection *connection = &table->connections[table->count++];
    connection->socket_fd = socket_fd;
    connection->connection_id = table->next_connection_id++;
    connection->sensor_id = 0;
    connection->marked_for_close = false;
    return true;
}

/* True when `candidate` (any connection other than the newest) is still
 * open and belongs to sensor_id, so it is an older duplicate to close. */
static bool is_older_duplicate(const gt_hub_connection *candidate, uint8_t sensor_id)
{
    return !candidate->marked_for_close && candidate->sensor_id == sensor_id;
}

/* Mark every other unmarked connection for connections[keep_index]'s
 * sensor: an old instance not yet reaped. Returns how many were marked. */
size_t gt_hub_conns_mark_older_duplicates(gt_hub_conn_table *table, size_t keep_index)
{
    uint8_t sensor_id = table->connections[keep_index].sensor_id;
    size_t marked_count = 0;
    /* Invariant: connections[0..connection_index-1] other than keep_index
     * that belong to this sensor are marked, and marked_count counts the
     * ones this call marked. */
    for (size_t connection_index = 0; connection_index < table->count; connection_index++) {
        gt_hub_connection *candidate = &table->connections[connection_index];
        if (connection_index == keep_index || !is_older_duplicate(candidate, sensor_id)) {
            continue;   /* the newest connection, or not a duplicate */
        }
        candidate->marked_for_close = true;
        marked_count++;
    }
    return marked_count;
}

/* Close and remove every marked connection. A removed entry is replaced by
 * the last one, which is then checked in the same slot, so none is
 * skipped. */
void gt_hub_conns_remove_marked(gt_hub_conn_table *table)
{
    size_t connection_index = 0;
    /* Invariant: connections[0..connection_index-1] are open and not marked
     * for close. */
    while (connection_index < table->count) {
        if (!table->connections[connection_index].marked_for_close) {
            connection_index++;
            continue;
        }
        close(table->connections[connection_index].socket_fd);
        table->connections[connection_index] = table->connections[table->count - 1];
        table->count--;
    }
}

/* Close every connection and leave the table empty. */
void gt_hub_conns_close_all(gt_hub_conn_table *table)
{
    /* Invariant: connections[0..connection_index-1] have been closed. */
    for (size_t connection_index = 0; connection_index < table->count; connection_index++) {
        close(table->connections[connection_index].socket_fd);
    }
    table->count = 0;
}
