#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include "http_req.h"
#include "ipc.h"

/* The dashboard's TCP side: a non-blocking HTTP/1.0 listener that plugs
 * into the caller's poll() loop, one thread, no blocking calls anywhere.
 *
 * Purpose: serve the page to phones on the home network without ever
 * holding up web_main's loop (and so its heartbeat). The limits are what
 * keep a slow, stuck or hostile client from doing that:
 *   - at most GT_WEB_CONN_MAX connections; another one is accepted and
 *     closed at once (counted in `refused`)
 *   - a request may be at most GT_HTTP_REQ_MAX bytes (431 after that)
 *   - a connection is closed GT_WEB_CONN_TIMEOUT_US after it was accepted,
 *     finished or not
 *   - sends use MSG_NOSIGNAL, so a client that vanishes mid-reply gives an
 *     error to count, never a SIGPIPE that would kill the process
 * The server knows nothing about plants: the caller's gt_web_respond_fn
 * fills in the body for each route (http_req.h). Errors (400 / 404 / 405
 * / 413 / 431) are answered here without calling it.
 *
 * gt_web_server is large (each connection has room for a whole reply), so
 * declare it static. */

#define GT_WEB_CONN_MAX         8u
#define GT_WEB_CONN_TIMEOUT_US  (5ull * 1000000u)
#define GT_WEB_HEADER_MAX       256u
#define GT_WEB_BODY_MAX         (64u * 1024u)
#define GT_WEB_REPLY_MAX        (GT_WEB_HEADER_MAX + GT_WEB_BODY_MAX)
#define GT_WEB_POLL_MAX         (GT_WEB_CONN_MAX + 1u)   /* listener + connections */

/* What gt_web_server_handle saw this call; bits, combined with |. */
#define GT_WEB_EV_REFUSED       0x01u   /* a connection over GT_WEB_CONN_MAX was closed */
#define GT_WEB_EV_BAD_REQUEST   0x02u   /* a 400, 413 or 431 was sent */
#define GT_WEB_EV_TIMEOUT       0x04u   /* a connection ran out of time */
#define GT_WEB_EV_WRITE_ERROR   0x08u   /* a reply couldn't be sent (client gone) */
#define GT_WEB_EV_ACCEPT_ERROR  0x10u   /* accept() failed with a real error */

/* The caller's answer for one route. */
typedef struct {
    int         status_code;    /* 200, or 500 / 503 if it can't answer */
    const char *content_type;   /* a constant string, e.g. gt_web_route_type(route) */
    size_t      body_len;       /* bytes written into body */
} gt_web_response;

/* Fill body (at most body_max bytes) and *response for `request`, whose
 * route is always one of the served routes (never NOT_FOUND or
 * BAD_METHOD). A POST's body is in request->body (request->body_len
 * bytes, not NUL-terminated). */
typedef void (*gt_web_respond_fn)(void *ctx, const gt_http_request *request, char *body,
                                  size_t body_max, gt_web_response *response);

/* One client connection. fd -1 = free slot. */
typedef struct {
    int      fd;
    uint64_t deadline_us;       /* closed after this (caller's monotonic clock) */
    char     request[GT_HTTP_REQ_MAX];
    size_t   request_len;
    int      writing;           /* 1 once the reply is built */
    char     reply[GT_WEB_REPLY_MAX];
    size_t   reply_len, reply_sent;
} gt_web_conn;

typedef struct {
    int               listen_fd;
    uint16_t          port;     /* the port bound (useful when asked for 0) */
    gt_web_respond_fn respond;
    void             *respond_ctx;
    gt_web_conn       conns[GT_WEB_CONN_MAX];
    char              body[GT_WEB_BODY_MAX];   /* scratch for respond() */
    /* totals since open */
    uint64_t          accepted, refused, served, bad_requests, timeouts, write_errors;
    int               last_errno;   /* of the last accept or send error */
} gt_web_server;

/* Listen on TCP `port` (0 = any free port; see server->port) on every
 * interface, or on 127.0.0.1 only if loopback_only (tests).
 *   GT_OK         listening
 *   GT_ERR_IO     socket, bind or listen failed (port in use, no
 *                 permission); errno says why, and nothing is left open
 *   GT_ERR_INVAL  NULL server or respond */
gt_status gt_web_server_open(gt_web_server *server, uint16_t port, int loopback_only,
                             gt_web_respond_fn respond, void *respond_ctx);

/* Fill fds (room for GT_WEB_POLL_MAX) with what to poll: the listener,
 * then each connection (reading or writing). Returns how many were set. */
size_t gt_web_server_poll_fds(const gt_web_server *server, struct pollfd *fds, size_t fds_max);

/* After poll(): accept, read, answer and send what is ready in fds, then
 * close connections past their deadline at mono_now_us. Returns the
 * GT_WEB_EV_* bits of what happened. NULL server is a no-op (0). */
unsigned gt_web_server_handle(gt_web_server *server, const struct pollfd *fds, size_t count,
                              uint64_t mono_now_us);

/* Connections open now. */
size_t gt_web_server_active(const gt_web_server *server);

/* Close every connection and the listener. Safe to call twice. */
void gt_web_server_close(gt_web_server *server);

#endif
