/* Unit tests for the dashboard's TCP connection handling
 * (src/web/web_server.c), with real sockets on 127.0.0.1.
 *
 * Purpose: prove the server answers a request end to end, refuses a
 * connection over its limit, closes a client that sends nothing once its
 * time is up, and survives a client that disappears mid-reply (no SIGPIPE,
 * the slot is freed). The clock is the test's own number passed to
 * gt_web_server_handle, so the 5 s limit is tested without waiting 5 s.
 * Implements WSC-01 through WSC-07.
 *
 * What these tests cannot prove: behaviour on the Pi's Wi-Fi, or with
 * many real browsers. The on-Pi check in the plan covers that. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "check.h"
#include "web_server.h"

static gt_web_server server;   /* static: room for 8 whole replies */
static size_t big_body_len;    /* respond() sends this many bytes when nonzero */

/* gt_web_respond_fn for the tests: a POST's own body echoed back, a fixed
 * small JSON, or big_body_len bytes of 'x' to make a reply too large to
 * send in one go. */
static void respond(void *ctx, const gt_http_request *request, char *body, size_t body_max,
                    gt_web_response *response)
{
    (void)ctx;
    response->status_code = 200;
    response->content_type = gt_web_route_type(request->route);
    if (request->route == GT_WEB_ROUTE_API_PLANT_SAVE && request->body_len <= body_max) {
        memcpy(body, request->body, request->body_len);
        response->body_len = request->body_len;
        return;
    }
    size_t length = big_body_len != 0 ? big_body_len : 8u;
    if (length > body_max) {
        length = body_max;
    }
    if (big_body_len != 0) {
        memset(body, 'x', length);
    } else {
        memcpy(body, "{\"ok\":1}", 8);
    }
    response->body_len = length;
}

/* Open the server on a free loopback port. */
static int open_server(void)
{
    big_body_len = 0;
    return gt_web_server_open(&server, 0, 1, respond, NULL) == GT_OK;
}

/* A client connected to the server (blocking, 1 s receive timeout), or -1. */
static int connect_client(int small_receive_buffer)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    if (small_receive_buffer) {
        int size = 1024;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
    }
    struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };   /* struct timeval: seconds + µs */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    struct sockaddr_in address;   /* an IPv4 address and port */
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons(server.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&address, sizeof address) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Run the server loop `turns` times at mono time now_us; returns the OR of
 * its event bits. */
static unsigned pump(int turns, uint64_t now_us)
{
    unsigned events = 0;
    /* Invariant: `turn` loop turns have run. */
    for (int turn = 0; turn < turns; turn++) {
        struct pollfd fds[GT_WEB_POLL_MAX];
        size_t count = gt_web_server_poll_fds(&server, fds, GT_WEB_POLL_MAX);
        poll(fds, count, 10);
        events |= gt_web_server_handle(&server, fds, count, now_us);
    }
    return events;
}

/* Read everything the server sent until it closed (or 1 s passed). */
static size_t read_all(int fd, char *out, size_t out_size)
{
    size_t length = 0;
    ssize_t got;   /* ssize_t: a signed size, so -1 can mean an error */
    /* Invariant: out[0..length) holds the bytes received so far. */
    while (length + 1u < out_size && (got = recv(fd, out + length, out_size - 1u - length, 0)) > 0) {
        length += (size_t)got;
    }
    out[length] = '\0';
    return length;
}

/* Send a request, run the server until it is done, read the reply. */
static size_t ask(const char *request, char *reply, size_t reply_size)
{
    int fd = connect_client(0);
    if (fd < 0) {
        return 0;
    }
    send(fd, request, strlen(request), 0);
    pump(20, 0);
    size_t length = read_all(fd, reply, reply_size);
    close(fd);
    return length;
}

/* 1 if `reply` starts with `prefix`. */
static int starts(const char *reply, const char *prefix)
{
    return strncmp(reply, prefix, strlen(prefix)) == 0;
}

/* ---- WSC-01: a GET for /api/status is answered and the connection closed ---- */
static void test_wsc01_serves_api_status(void)
{
    CHECK_EQ(gt_web_server_open(NULL, 0, 1, respond, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_web_server_open(&server, 0, 1, NULL, NULL), GT_ERR_INVAL);
    CHECK(open_server());
    CHECK(server.port != 0);
    char reply[1024];
    size_t length = ask("GET /api/status HTTP/1.1\r\nHost: localhost\r\n\r\n", reply, sizeof reply);
    CHECK(length > 0);
    CHECK(starts(reply, "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
                         "Content-Length: 8\r\n"));
    CHECK(length >= 8 && strcmp(reply + length - 8u, "{\"ok\":1}") == 0);
    CHECK_EQ(gt_web_server_active(&server), 0);
    CHECK_EQ(server.served, 1);
    gt_web_server_close(&server);
    gt_web_server_close(&server);   /* twice is safe */
}

/* ---- WSC-02: unknown paths, other methods and garbage get error codes ---- */
static void test_wsc02_errors_answered(void)
{
    CHECK(open_server());
    char reply[1024];
    ask("GET /nope HTTP/1.0\r\n\r\n", reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 404 Not Found\r\n"));
    ask("POST / HTTP/1.0\r\n\r\n", reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 405 Method Not Allowed\r\n"));
    ask("BLAH\r\n\r\n", reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 400 Bad Request\r\n"));
    CHECK_EQ(server.bad_requests, 1);
    CHECK_EQ(gt_web_server_active(&server), 0);
    gt_web_server_close(&server);
}

/* ---- WSC-03: a client that sends nothing is closed after 5 s ---- */
static void test_wsc03_idle_client_times_out(void)
{
    CHECK(open_server());
    int fd = connect_client(0);
    CHECK(fd >= 0);
    pump(3, 0);
    CHECK_EQ(gt_web_server_active(&server), 1);
    CHECK_EQ(pump(1, GT_WEB_CONN_TIMEOUT_US) & GT_WEB_EV_TIMEOUT, 0);   /* exactly at the limit */
    unsigned events = pump(1, GT_WEB_CONN_TIMEOUT_US + 1u);
    CHECK(events & GT_WEB_EV_TIMEOUT);
    CHECK_EQ(gt_web_server_active(&server), 0);
    CHECK_EQ(server.timeouts, 1);
    char byte;
    CHECK_EQ(recv(fd, &byte, 1, 0), 0);   /* the client sees the close */
    close(fd);
    gt_web_server_close(&server);
}

/* ---- WSC-04: a connection over the limit of 8 is refused ---- */
static void test_wsc04_ninth_client_refused(void)
{
    CHECK(open_server());
    int clients[GT_WEB_CONN_MAX + 1u];
    unsigned events = 0;
    /* Invariant: clients 0..index-1 are connected and accepted. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX + 1u; index++) {
        clients[index] = connect_client(0);
        events |= pump(2, 0);
    }
    CHECK(events & GT_WEB_EV_REFUSED);
    CHECK_EQ(server.accepted, GT_WEB_CONN_MAX);
    CHECK_EQ(server.refused, 1);
    CHECK_EQ(gt_web_server_active(&server), GT_WEB_CONN_MAX);
    /* Invariant: clients 0..index-1 are closed. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX + 1u; index++) {
        if (clients[index] >= 0) {
            close(clients[index]);
        }
    }
    gt_web_server_close(&server);
}

/* ---- WSC-05: a client gone mid-reply frees its slot, no SIGPIPE ----
 * A 60 KiB reply to a client with a tiny receive buffer that closes at
 * once: the send fails part way. Reaching the next CHECK at all proves
 * the process was not killed by SIGPIPE. */
static void test_wsc05_vanished_client_survives(void)
{
    CHECK(open_server());
    big_body_len = 60u * 1024u;
    int fd = connect_client(1);
    CHECK(fd >= 0);
    const char *request = "GET /api/history HTTP/1.0\r\n\r\n";
    send(fd, request, strlen(request), 0);
    pump(3, 0);
    close(fd);
    pump(20, 0);
    pump(1, GT_WEB_CONN_TIMEOUT_US + 1u);   /* at worst, its time runs out */
    CHECK_EQ(gt_web_server_active(&server), 0);
    gt_web_server_close(&server);
}

/* ---- WSC-06: a request split across several sends is answered ---- */
static void test_wsc06_split_request(void)
{
    CHECK(open_server());
    int fd = connect_client(0);
    CHECK(fd >= 0);
    send(fd, "GET /app.js HT", 14, 0);
    pump(3, 0);
    CHECK_EQ(gt_web_server_active(&server), 1);   /* still waiting for the rest */
    send(fd, "TP/1.0\r\n\r\n", 10, 0);
    pump(10, 0);
    char reply[1024];
    read_all(fd, reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 200 OK\r\nContent-Type: text/javascript"));
    close(fd);
    gt_web_server_close(&server);
}

/* ---- WSC-07: a POST whose body arrives later reaches respond() whole ----
 * The headers come first, the body in a second send; a too-large body is
 * answered 413 without calling respond(). */
static void test_wsc07_post_body_split(void)
{
    CHECK(open_server());
    int fd = connect_client(0);
    CHECK(fd >= 0);
    const char *head = "POST /api/plant HTTP/1.1\r\nContent-Length: 13\r\n\r\n";
    send(fd, head, strlen(head), 0);
    pump(3, 0);
    CHECK_EQ(gt_web_server_active(&server), 1);   /* still waiting for the body */
    send(fd, "name=Fern&a=1", 13, 0);
    pump(10, 0);
    char reply[1024];
    size_t length = read_all(fd, reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
                        "Content-Length: 13\r\n"));
    CHECK(length >= 13 && strcmp(reply + length - 13u, "name=Fern&a=1") == 0);
    close(fd);

    ask("POST /api/plant HTTP/1.1\r\nContent-Length: 5000\r\n\r\n", reply, sizeof reply);
    CHECK(starts(reply, "HTTP/1.0 413 Content Too Large\r\n"));
    CHECK_EQ(server.bad_requests, 1);
    gt_web_server_close(&server);
}

static const test_case_t tests[] = {
    {"WSC-01", "a GET for /api/status is answered", test_wsc01_serves_api_status},
    {"WSC-02", "errors get 404 / 405 / 400", test_wsc02_errors_answered},
    {"WSC-03", "an idle client is closed after 5 s", test_wsc03_idle_client_times_out},
    {"WSC-04", "a ninth connection is refused", test_wsc04_ninth_client_refused},
    {"WSC-05", "a client gone mid-reply frees its slot", test_wsc05_vanished_client_survives},
    {"WSC-06", "a request split across sends is answered", test_wsc06_split_request},
    {"WSC-07", "a POST body sent later arrives whole", test_wsc07_post_body_split},
};

int main(void)
{
    return RUN_TESTS(tests);
}
