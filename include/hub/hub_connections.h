#ifndef HUB_CONNECTIONS_H
#define HUB_CONNECTIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_server.h"

/* hub_connections: the hub rx loop's table of open sensor connections
 * (hub_server.c). The loop accepts and reads the sockets; this table only
 * remembers them, numbers them, picks the older duplicates to close
 * (DESIGN.md Hub row: keep the newest) and closes the ones marked.
 *
 * A connection to be closed is marked (`marked_for_close`) during a pass
 * and removed afterwards by gt_hub_conns_remove_marked, so the poll() list
 * and the table keep the same order while the pass runs. Nothing here
 * logs: the caller logs what the return values report. Tested with plain
 * file descriptors (tests/hub/test_hub_connections.c). */

/* One sensor connection. sensor_id is 0 until its first accepted message
 * says which sensor it is. */
typedef struct {
    int      socket_fd;
    uint32_t connection_id;     /* counts up from 1, never reused (fds are) */
    uint8_t  sensor_id;
    bool     marked_for_close;
} gt_hub_connection;

/* The table: connections[0..count-1] are in use. */
typedef struct {
    gt_hub_connection connections[GT_HUB_MAX_SENSOR_CONNS];
    size_t            count;
    uint32_t          next_connection_id;
} gt_hub_conn_table;

/* An empty table whose first connection will get connection_id 1. */
void gt_hub_conns_init(gt_hub_conn_table *table);

/* Add an accepted socket as a new connection with the next connection_id,
 * sensor unknown (0), not marked. Returns false, leaving socket_fd open
 * for the caller to close, when the table already holds
 * GT_HUB_MAX_SENSOR_CONNS. */
bool gt_hub_conns_add(gt_hub_conn_table *table, int socket_fd);

/* A sensor's first message on connections[keep_index] just arrived: mark
 * every other unmarked connection for the same sensor to close. Returns
 * how many were marked (the caller logs one sensor_duplicate_client line
 * for each). */
size_t gt_hub_conns_mark_older_duplicates(gt_hub_conn_table *table, size_t keep_index);

/* Close and remove every marked connection. The order of the rest may
 * change (poll()'s list is rebuilt every pass). */
void gt_hub_conns_remove_marked(gt_hub_conn_table *table);

/* Close every connection and leave the table empty. */
void gt_hub_conns_close_all(gt_hub_conn_table *table);

#endif
