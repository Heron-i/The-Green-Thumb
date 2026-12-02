/* systemd's sd_notify protocol, by hand (step E9; sd_notify.h).
 *
 * Purpose: let the supervisor tell systemd "ready", "still alive" and
 * "stopping" without linking libsystemd. Each message is one datagram of
 * plain text to the AF_UNIX SOCK_DGRAM socket named in NOTIFY_SOCKET,
 * sent without waiting, like a heartbeat (heartbeat_client.c). Tested over
 * a real socket in /tmp (tests/supervisor/test_sd_notify.c). */
#include "sd_notify.h"

#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Set up the notifier (sd_notify.h). It is made off first, so every early
 * return leaves it safe to send and close. */
gt_status gt_sd_notify_open(gt_sd_notify *notifier, const char *notify_socket)
{
    if (notifier == NULL) {
        return GT_ERR_INVAL;
    }
    memset(notifier, 0, sizeof *notifier);
    notifier->socket_fd = -1;
    if (notify_socket == NULL || notify_socket[0] == '\0') {
        return GT_OK;   /* not started by systemd: stay off */
    }
    if (strlen(notify_socket) >= sizeof notifier->address) {
        return GT_ERR_INVAL;
    }

    int socket_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (socket_fd < 0) {
        return GT_ERR_IO;
    }
    notifier->socket_fd = socket_fd;
    strcpy(notifier->address, notify_socket);
    notifier->abstract = notify_socket[0] == '@';
    return GT_OK;
}

/* Send one message (sd_notify.h). For an abstract address the '@' is
 * swapped for '\0', and the address length passed to sendto() counts only
 * the name's own bytes: the kernel compares abstract names byte for byte
 * over exactly that length, so trailing zeros would make a different
 * name. A path address is passed whole, as for a heartbeat. */
gt_status gt_sd_notify_send(gt_sd_notify *notifier, const char *message)
{
    if (notifier == NULL || message == NULL) {
        return GT_ERR_INVAL;
    }
    if (notifier->socket_fd < 0) {
        return GT_OK;   /* off */
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    size_t name_length = strlen(notifier->address);
    memcpy(address.sun_path, notifier->address, name_length);
    socklen_t address_length = sizeof address;
    if (notifier->abstract) {
        address.sun_path[0] = '\0';
        address_length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + name_length);
    }

    size_t message_length = strlen(message);   /* systemd wants no '\0' */
    ssize_t sent = sendto(notifier->socket_fd, message, message_length,
                          MSG_DONTWAIT | MSG_NOSIGNAL,
                          (const struct sockaddr *)&address, address_length);
    return sent == (ssize_t)message_length ? GT_OK : GT_ERR_IO;
}

/* Close and turn off (sd_notify.h). Setting -1 makes a second close
 * harmless, as in gt_hb_client_close. */
void gt_sd_notify_close(gt_sd_notify *notifier)
{
    if (notifier == NULL || notifier->socket_fd < 0) {
        return;
    }
    close(notifier->socket_fd);
    notifier->socket_fd = -1;
}
