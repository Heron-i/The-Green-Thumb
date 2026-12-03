#ifndef STORAGE_FEED_CLIENT_H
#define STORAGE_FEED_CLIENT_H

/* storage_feed_client: how the storage_feed test tool connects to
 * storage.sock the way a freshly started hub does: connect, read the
 * seq_resume reply, and pick the next seq to send (gt_next_seq).
 *
 * Linux model: an AF_UNIX SOCK_SEQPACKET client, so each send() or recv()
 * is one whole message. These print their errors to stderr with a
 * "storage_feed:" prefix, as the tool always has. */
#include <stdint.h>

#include "storage_proto.h"

/* How long to wait for storage's seq_resume reply after connecting. */
#define GT_FEED_REPLY_WAIT_MS 2000

/* Connect to the socket at `path`. Returns the fd, or -1 after printing why
 * (a failed connect is not printed when quiet is 1: reconnect mode expects
 * them while storage is down; a path too long always is). */
int gt_feed_connect(const char *path, int quiet);

/* Wait up to GT_FEED_REPLY_WAIT_MS for the seq_resume reply on fd and
 * decode it into *resume_out. Returns 1 on success, or 0 after printing
 * why (no reply in time, storage closed, wrong size or failed decode). */
int gt_feed_read_resume(int fd, gt_resume *resume_out);

/* Connect, read seq_resume, pick the next seq with gt_next_seq (has_own
 * and own_next are passed straight to it) and print the usual
 * "seq_resume: ..." line to stdout. quiet is as for gt_feed_connect.
 * Returns the fd with *next_out set, or -1 on any failure. */
int gt_feed_open_session(const char *path, int quiet, int has_own, uint32_t own_next,
                         uint32_t *next_out);

#endif
