/* Unit tests for storage_feed's connection to storage.sock
 * (src/storage/storage_feed_client.c): gt_feed_connect and
 * gt_feed_read_resume.
 *
 * Purpose: prove the feed only starts sending once it holds a real
 * connection and a well-formed seq_resume reply: a missing socket or a
 * path too long for an AF_UNIX address gives no connection; and a reply
 * that is the wrong size, has a bad header, or never comes because
 * storage closed the connection is refused, so the feed never picks its
 * next seq from garbage. Replies are fed through a socketpair (two
 * already-connected sockets in one process), so no storage process is
 * needed. Run under make test / asan / memcheck. Implements FDC-01
 * through FDC-07.
 *
 * What these tests cannot prove: the 2 s reply timeout against a storage
 * that accepts but never answers (checked by hand with storage_feed). The
 * refusal cases print one "storage_feed: ..." line each to stderr; that
 * is the feed's normal error output, not a test failure. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "listen_sock.h"
#include "storage_feed_client.h"
#include "storage_proto.h"

#define LISTEN_BACKLOG 4

/* A connected SOCK_SEQPACKET pair: the test writes storage's reply into
 * ends[1], and the code under test reads it from ends[0]. Returns 1 on
 * success. */
static int make_pair(int ends[2])
{
    return socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ends) == 0;
}

/* ---- FDC-01: connecting to a missing socket fails ---- */
static void test_fdc01_missing_socket(void)
{
    CHECK_EQ(gt_feed_connect("/tmp/gt-fdc-does-not-exist.sock", 1), -1);
}

/* ---- FDC-02: a path too long for AF_UNIX fails ---- */
static void test_fdc02_path_too_long(void)
{
    char long_path[200];
    memset(long_path, 'a', sizeof long_path - 1);
    long_path[0] = '/';
    long_path[sizeof long_path - 1] = '\0';
    CHECK_EQ(gt_feed_connect(long_path, 1), -1);
}

/* ---- FDC-03: connecting to a listening socket works ---- */
static void test_fdc03_connects(void)
{
    char dir[32] = "/tmp/gt-fdc-XXXXXX";   /* the X's are filled in by mkdtemp */
    CHECK(mkdtemp(dir) != NULL);
    char sock_path[64];
    snprintf(sock_path, sizeof sock_path, "%s/storage.sock", dir);
    int listen_fd = -1;
    CHECK_EQ(gt_listen_bind(sock_path, LISTEN_BACKLOG, &listen_fd), GT_OK);
    int conn_fd = gt_feed_connect(sock_path, 0);
    CHECK(conn_fd >= 0);
    if (conn_fd >= 0) {
        close(conn_fd);
    }
    if (listen_fd >= 0) {
        close(listen_fd);
    }
    unlink(sock_path);
    rmdir(dir);
}

/* ---- FDC-04: a valid seq_resume reply is decoded ---- */
static void test_fdc04_valid_reply(void)
{
    int ends[2];
    CHECK(make_pair(ends));
    const gt_resume sent = { .has_last = 1, .seq = 41 };
    uint8_t reply[GT_RESUME_SIZE];
    CHECK_EQ(gt_resume_encode(&sent, reply), GT_OK);
    CHECK_EQ(send(ends[1], reply, sizeof reply, 0), (long)sizeof reply);
    gt_resume received = { .has_last = 0, .seq = 0 };
    CHECK_EQ(gt_feed_read_resume(ends[0], &received), 1);
    CHECK_EQ(received.has_last, 1);
    CHECK_EQ(received.seq, 41);
    close(ends[0]);
    close(ends[1]);
}

/* ---- FDC-05: a reply of the wrong size is refused ---- */
static void test_fdc05_wrong_size(void)
{
    int ends[2];
    CHECK(make_pair(ends));
    const uint8_t short_reply[GT_RESUME_SIZE - 1] = { 0 };
    CHECK_EQ(send(ends[1], short_reply, sizeof short_reply, 0), (long)sizeof short_reply);
    gt_resume received;
    CHECK_EQ(gt_feed_read_resume(ends[0], &received), 0);
    close(ends[0]);
    close(ends[1]);
}

/* ---- FDC-06: a reply with a bad header is refused ---- */
static void test_fdc06_bad_header(void)
{
    int ends[2];
    CHECK(make_pair(ends));
    const gt_resume sent = { .has_last = 1, .seq = 41 };
    uint8_t reply[GT_RESUME_SIZE];
    CHECK_EQ(gt_resume_encode(&sent, reply), GT_OK);
    reply[0] ^= 0xFFu;   /* break the magic byte */
    CHECK_EQ(send(ends[1], reply, sizeof reply, 0), (long)sizeof reply);
    gt_resume received;
    CHECK_EQ(gt_feed_read_resume(ends[0], &received), 0);
    close(ends[0]);
    close(ends[1]);
}

/* ---- FDC-07: storage closing without a reply is refused ---- */
static void test_fdc07_closed_no_reply(void)
{
    int ends[2];
    CHECK(make_pair(ends));
    close(ends[1]);   /* storage goes away before answering */
    gt_resume received;
    CHECK_EQ(gt_feed_read_resume(ends[0], &received), 0);
    close(ends[0]);
}

static const test_case_t tests[] = {
    { "FDC-01", "connecting to a missing socket fails", test_fdc01_missing_socket },
    { "FDC-02", "a path too long for AF_UNIX fails", test_fdc02_path_too_long },
    { "FDC-03", "connecting to a listening socket works", test_fdc03_connects },
    { "FDC-04", "a valid seq_resume reply is decoded", test_fdc04_valid_reply },
    { "FDC-05", "a reply of the wrong size is refused", test_fdc05_wrong_size },
    { "FDC-06", "a reply with a bad header is refused", test_fdc06_bad_header },
    { "FDC-07", "storage closing with no reply refused", test_fdc07_closed_no_reply },
};

int main(void) { return RUN_TESTS(tests); }
