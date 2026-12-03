/* storage_feed_client: storage_feed's connection to storage.sock (see
 * storage_feed_client.h). */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "storage_feed_client.h"

int gt_feed_connect(const char *path, int quiet)
{
    struct sockaddr_un addr;   /* an AF_UNIX address: the family and a file path */
    memset(&addr, 0, sizeof addr);
    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "storage_feed: socket path too long\n");
        return -1;
    }
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0 || connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        if (!quiet) {
            fprintf(stderr, "storage_feed: %s: %s\n", path, strerror(errno));
        }
        if (fd >= 0) {
            close(fd);
        }
        return -1;
    }
    return fd;
}

/* The buffer is one byte bigger than a reply because SOCK_SEQPACKET
 * silently cuts off a longer message; the extra byte makes an oversized
 * reply show up as the wrong size instead of passing. */
int gt_feed_read_resume(int fd, gt_resume *resume_out)
{
    struct pollfd wait_for = { .fd = fd, .events = POLLIN, .revents = 0 };
    uint8_t reply[GT_RESUME_SIZE + 1];
    if (poll(&wait_for, 1, GT_FEED_REPLY_WAIT_MS) != 1) {
        fprintf(stderr, "storage_feed: no seq_resume reply within %d ms\n",
                GT_FEED_REPLY_WAIT_MS);
        return 0;
    }
    ssize_t got = recv(fd, reply, sizeof reply, 0);
    if (got != GT_RESUME_SIZE || gt_resume_decode(reply, resume_out) != GT_OK) {
        fprintf(stderr, "storage_feed: bad seq_resume reply (%ld bytes)\n", (long)got);
        return 0;
    }
    return 1;
}

int gt_feed_open_session(const char *path, int quiet, int has_own, uint32_t own_next,
                         uint32_t *next_out)
{
    int fd = gt_feed_connect(path, quiet);
    gt_resume resume;
    if (fd < 0 || !gt_feed_read_resume(fd, &resume)) {
        if (fd >= 0) {
            close(fd);
        }
        return -1;
    }
    if (gt_next_seq(has_own, own_next, &resume, next_out) != GT_OK) {
        fprintf(stderr, "storage_feed: no next seq after %lu\n", (unsigned long)resume.seq);
        close(fd);
        return -1;
    }
    if (resume.has_last) {
        printf("seq_resume: last=%lu, sending from %lu\n", (unsigned long)resume.seq,
               (unsigned long)*next_out);
    } else {
        printf("seq_resume: empty log, sending from %lu\n", (unsigned long)*next_out);
    }
    return fd;
}
