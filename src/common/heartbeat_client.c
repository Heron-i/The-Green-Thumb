/* Heartbeat client (step E6; heartbeat.h, "Heartbeat client").
 *
 * Purpose: let each child send its 1 Hz heartbeat to the supervisor on
 * sup.sock without ever slowing or stopping the child's real work. The
 * socket is AF_UNIX SOCK_DGRAM (Sensor-Pipeline.md, Decisions (Mechanism
 * E)): no connection, so nothing to reconnect; every send is non-blocking,
 * so a hung supervisor only makes beats fail. The client never logs: it
 * returns GT_HB_EV_* flags and the caller logs them.
 *
 * This file makes its own socket calls instead of going through the
 * ipc_sock.c seam. That seam exists to test SEQPACKET connect / reconnect
 * / ring logic against a fake; a beat has none of that, so (as PF-16
 * already allows for servers) it is tested over a real socket instead
 * (tests/common/test_hb_client.c). */
#include "heartbeat.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* GT_ERR_INVAL if child_id is outside 1..GT_CHILD_COUNT or the path has no
 * room for its ending '\0' (GT_HB_SOCK_PATH_MAX is the size of the
 * client's sup_sock_path); GT_OK otherwise. A NULL or empty path is fine
 * here: it means "run without beats". */
static gt_status check_open_args(gt_child_id child_id, const char *sup_sock_path)
{
    unsigned child_number = (unsigned)child_id;
    int child_ok = child_number >= GT_CHILD_STORAGE && child_number <= GT_CHILD_COUNT;
    int path_fits = sup_sock_path == NULL || strlen(sup_sock_path) < GT_HB_SOCK_PATH_MAX;
    return (child_ok && path_fits) ? GT_OK : GT_ERR_INVAL;
}

/* Set up the client (heartbeat.h). It is made disabled first, so every
 * early return leaves it safe to tick and close. */
gt_status gt_hb_client_open(gt_hb_client *client, gt_child_id child_id,
                            const char *sup_sock_path)
{
    if (client == NULL) {
        return GT_ERR_INVAL;
    }
    memset(client, 0, sizeof *client);
    client->socket_fd = -1;

    gt_status status = check_open_args(child_id, sup_sock_path);
    if (status != GT_OK || sup_sock_path == NULL || sup_sock_path[0] == '\0') {
        return status;   /* bad arguments, or no GT_SUP_SOCK: run without beats */
    }

    /* SOCK_NONBLOCK: no call on it ever waits. SOCK_CLOEXEC: the socket is
     * closed if this process exec()s another program. */
    int socket_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (socket_fd < 0) {
        return GT_ERR_IO;
    }
    client->socket_fd = socket_fd;
    strcpy(client->sup_sock_path, sup_sock_path);
    client->child_id = (uint8_t)child_id;
    client->pid = (uint32_t)getpid();
    client->next_beat_ms = 0;   /* the first tick beats at once */
    return GT_OK;
}

/* Update the client's "failed spell" state after one sendto() and return
 * the event to report, if any: GT_HB_EV_SEND_ERROR on the first failure of
 * a spell, GT_HB_EV_RECONNECT on the first success after one, else 0.
 * sent is sendto()'s result (bytes sent, or -1 with errno set). */
static unsigned note_send_result(gt_hb_client *client, ssize_t sent)
{
    unsigned event = 0;
    if (sent != (ssize_t)GT_HB_SIZE) {
        client->last_errno = sent < 0 ? errno : EMSGSIZE;
        if (!client->in_failed_spell) {
            event = GT_HB_EV_SEND_ERROR;   /* first failure of this spell */
        }
        client->in_failed_spell = 1;
    } else {
        if (client->in_failed_spell) {
            event = GT_HB_EV_RECONNECT;    /* first success after a spell */
        }
        client->in_failed_spell = 0;
    }
    return event;
}

/* Send a beat if one is due (heartbeat.h). The next beat is scheduled a
 * full period after this one whether it got through or not, so a missing
 * supervisor costs one failed sendto() a second, never a tight retry
 * loop. sendto() names the address on every call, because a SOCK_DGRAM
 * socket that was never connect()ed has no fixed peer: that is what lets
 * a restarted supervisor's new sup.sock receive the very next beat. */
unsigned gt_hb_client_tick(gt_hb_client *client, uint64_t now_ms,
                           uint32_t progress, uint32_t stall_ms)
{
    if (client == NULL || client->socket_fd < 0 || now_ms < client->next_beat_ms) {
        return 0;   /* disabled, or not due yet */
    }
    client->next_beat_ms = now_ms + GT_HB_PERIOD_MS;

    gt_hb beat = { .type = GT_HB_BEAT, .child_id = client->child_id, .pid = client->pid,
                   .progress = progress, .stall_ms = stall_ms };
    uint8_t wire[GT_HB_SIZE];
    if (gt_hb_encode(&beat, wire) != GT_OK) {
        return 0;   /* can't happen: open checked child_id, and pid != 0 */
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, client->sup_sock_path);

    /* MSG_DONTWAIT: fail with EAGAIN rather than wait for room.
     * MSG_NOSIGNAL: never raise SIGPIPE, which would kill the child. */
    ssize_t sent = sendto(client->socket_fd, wire, sizeof wire, MSG_DONTWAIT | MSG_NOSIGNAL,
                          (const struct sockaddr *)&address, sizeof address);
    return note_send_result(client, sent);
}

/* Close the socket and disable the client (heartbeat.h). Setting the
 * descriptor to -1 is what makes a second close harmless: without it, the
 * second close() could shut a descriptor this process has since reused
 * for something else. */
void gt_hb_client_close(gt_hb_client *client)
{
    if (client == NULL || client->socket_fd < 0) {
        return;
    }
    close(client->socket_fd);
    client->socket_fd = -1;
}
