#ifndef HUB_READER_H
#define HUB_READER_H

#include <stddef.h>

#include "hub_connections.h"
#include "hub_server.h"

/* hub_reader: read one message from one sensor connection and act on it,
 * for the hub's rx loop (hub_server.c). It receives and decodes the frame,
 * has gt_hub_accept judge it, logs what happened, marks older duplicate
 * connections for a new client, and pushes the record to the sender. The
 * loop decides when to call it; this module never waits (MSG_DONTWAIT).
 * Tested over a socketpair (tests/hub/test_hub_reader.c). */

/* What reading one connection came to. */
typedef enum {
    GT_HUB_READ_GOT_MESSAGE,   /* handled one; there may be more */
    GT_HUB_READ_EMPTY,         /* nothing waiting */
    GT_HUB_READ_CLOSE          /* hung up or bad frame: close the connection */
} gt_hub_read_outcome;

/* Read and handle one message from table->connections[connection_index]
 * without waiting. Uses config's hub, sender and log callback. */
gt_hub_read_outcome gt_hub_read_message(const gt_hub_serve_ctx *config, gt_hub_conn_table *table,
                                        size_t connection_index);

#endif
