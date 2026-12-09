/* The dashboard's TCP listener and connections (see web_server.h).
 *
 * Purpose: move bytes between sockets and http_req.c without ever
 * blocking. Each connection goes: accepted -> reading (until the request's
 * blank line) -> writing (header + body, maybe over several poll turns) ->
 * closed. Every socket is O_NONBLOCK, so a recv or send that can't go on
 * returns EAGAIN and the connection waits for its next poll() turn. */
#include "web_server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define LISTEN_BACKLOG 16

/* Make fd non-blocking. 0 on success. */
static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

gt_status gt_web_server_open(gt_web_server *server, uint16_t port, int loopback_only,
                             gt_web_respond_fn respond, void *respond_ctx)
{
    if (server == NULL || respond == NULL) {
        return GT_ERR_INVAL;
    }
    memset(server, 0, sizeof *server);
    server->listen_fd = -1;
    /* Invariant: slots 0..index-1 are marked free. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX; index++) {
        server->conns[index].fd = -1;
    }
    server->respond = respond;
    server->respond_ctx = respond_ctx;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return GT_ERR_IO;
    }
    /* SO_REUSEADDR: a restarted server can bind again at once, even while
     * the old one's closed connections linger in TIME_WAIT. */
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
    struct sockaddr_in address;   /* an IPv4 address and port, in network byte order */
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    socklen_t address_len = sizeof address;   /* socklen_t: the sockets API's size type */
    if (bind(fd, (struct sockaddr *)&address, sizeof address) != 0
        || listen(fd, LISTEN_BACKLOG) != 0 || set_nonblocking(fd) != 0
        || getsockname(fd, (struct sockaddr *)&address, &address_len) != 0) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return GT_ERR_IO;
    }
    server->listen_fd = fd;
    server->port = ntohs(address.sin_port);
    return GT_OK;
}

/* Close a connection and free its slot. */
static void drop(gt_web_conn *conn)
{
    if (conn->fd >= 0) {
        close(conn->fd);
    }
    conn->fd = -1;
    conn->request_len = 0;
    conn->writing = 0;
    conn->reply_len = 0;
    conn->reply_sent = 0;
}

size_t gt_web_server_active(const gt_web_server *server)
{
    size_t active = 0;
    if (server == NULL) {
        return 0;
    }
    /* Invariant: active counts the open slots among 0..index-1. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX; index++) {
        active += server->conns[index].fd >= 0;
    }
    return active;
}

void gt_web_server_close(gt_web_server *server)
{
    if (server == NULL) {
        return;
    }
    /* Invariant: slots 0..index-1 are closed. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX; index++) {
        drop(&server->conns[index]);
    }
    if (server->listen_fd >= 0) {
        close(server->listen_fd);
    }
    server->listen_fd = -1;
}

size_t gt_web_server_poll_fds(const gt_web_server *server, struct pollfd *fds, size_t fds_max)
{
    size_t count = 0;
    if (server == NULL || fds == NULL) {
        return 0;
    }
    if (server->listen_fd >= 0 && count < fds_max) {
        fds[count++] = (struct pollfd){ .fd = server->listen_fd, .events = POLLIN };
    }
    /* Invariant: fds[0..count) holds the listener and open slots before index. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX && count < fds_max; index++) {
        const gt_web_conn *conn = &server->conns[index];
        if (conn->fd >= 0) {
            fds[count++] = (struct pollfd){ .fd = conn->fd,
                                            .events = conn->writing ? POLLOUT : POLLIN };
        }
    }
    return count;
}

/* Accept every waiting connection: into a free slot, or closed at once
 * when all GT_WEB_CONN_MAX are in use. */
static unsigned accept_all(gt_web_server *server, uint64_t mono_now_us)
{
    unsigned events = 0;
    /* Invariant: every connection accepted so far has a slot or was closed. */
    for (;;) {
        int fd = accept(server->listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR
                && errno != ECONNABORTED) {
                server->last_errno = errno;
                events |= GT_WEB_EV_ACCEPT_ERROR;
            }
            return events;
        }
        gt_web_conn *slot = NULL;
        /* Invariant: slots 0..index-1 are all in use. */
        for (size_t index = 0; index < GT_WEB_CONN_MAX && slot == NULL; index++) {
            if (server->conns[index].fd < 0) {
                slot = &server->conns[index];
            }
        }
        if (slot == NULL || set_nonblocking(fd) != 0) {
            close(fd);
            server->refused++;
            events |= GT_WEB_EV_REFUSED;
            continue;
        }
        drop(slot);
        slot->fd = fd;
        slot->deadline_us = mono_now_us + GT_WEB_CONN_TIMEOUT_US;
        server->accepted++;
    }
}

/* Build the reply in conn->reply: an error answered here, or the caller's
 * body for a served route. */
static unsigned build_reply(gt_web_server *server, gt_web_conn *conn,
                            gt_http_parse_result result, const gt_http_request *request)
{
    unsigned events = 0;
    gt_web_response response = { .status_code = 200,
                                 .content_type = gt_web_route_type(request->route) };
    const char *error_text = NULL;
    if (result == GT_HTTP_PARSE_BAD) {
        response.status_code = 400;
    } else if (result == GT_HTTP_PARSE_TOO_BIG) {
        response.status_code = 431;
    } else if (result == GT_HTTP_PARSE_BODY_TOO_BIG) {
        response.status_code = 413;
    } else if (request->route == GT_WEB_ROUTE_NOT_FOUND) {
        response.status_code = 404;
    } else if (request->route == GT_WEB_ROUTE_BAD_METHOD) {
        response.status_code = 405;
    } else {
        server->respond(server->respond_ctx, request, server->body, sizeof server->body,
                        &response);
        if (response.body_len > sizeof server->body || response.content_type == NULL) {
            response = (gt_web_response){ .status_code = 500 };
        }
    }
    if (response.status_code >= 400) {
        if (result != GT_HTTP_PARSE_DONE) {
            server->bad_requests++;
            events |= GT_WEB_EV_BAD_REQUEST;
        }
        if (response.body_len == 0) {
            error_text = gt_http_reason(response.status_code);
            response.content_type = "text/plain; charset=utf-8";
            response.body_len = strlen(error_text);
            memcpy(server->body, error_text, response.body_len);
        }
    }
    size_t header_len = 0;
    if (gt_http_header(conn->reply, GT_WEB_HEADER_MAX, response.status_code,
                       response.content_type, response.body_len, &header_len) != GT_OK) {
        header_len = 0;   /* can't happen with the fixed types; send nothing then */
        response.body_len = 0;
    }
    memcpy(conn->reply + header_len, server->body, response.body_len);
    conn->reply_len = header_len + response.body_len;
    conn->reply_sent = 0;
    conn->writing = 1;
    return events;
}

/* Read what has arrived; once the request is complete, build the reply.
 * Returns the event bits; drops the connection if the client went away. */
static unsigned read_request(gt_web_server *server, gt_web_conn *conn)
{
    size_t room = sizeof conn->request - conn->request_len;
    ssize_t got = recv(conn->fd, conn->request + conn->request_len, room, 0);   /* ssize_t: signed size */
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return 0;
    }
    if (got <= 0) {
        drop(conn);   /* closed before finishing its request, or a reset */
        return 0;
    }
    conn->request_len += (size_t)got;
    gt_http_request request = { .route = GT_WEB_ROUTE_NOT_FOUND, .body = NULL, .body_len = 0 };
    gt_http_parse_result result = gt_http_parse_request(conn->request, conn->request_len,
                                                        &request);
    if (result == GT_HTTP_PARSE_MORE) {
        return 0;
    }
    return build_reply(server, conn, result, &request);
}

/* Send as much of the reply as the socket takes; close when all is sent
 * or the client is gone. */
static unsigned write_reply(gt_web_server *server, gt_web_conn *conn)
{
    /* Invariant: reply[0..reply_sent) has been sent. */
    while (conn->reply_sent < conn->reply_len) {
        ssize_t sent = send(conn->fd, conn->reply + conn->reply_sent,
                            conn->reply_len - conn->reply_sent, MSG_NOSIGNAL);
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return 0;   /* the socket is full: wait for POLLOUT */
        }
        if (sent <= 0) {
            server->last_errno = errno;
            server->write_errors++;
            drop(conn);
            return GT_WEB_EV_WRITE_ERROR;
        }
        conn->reply_sent += (size_t)sent;
    }
    server->served++;
    shutdown(conn->fd, SHUT_WR);   /* tell the client the reply is complete */
    drop(conn);
    return 0;
}

/* The slot holding fd, or NULL. */
static gt_web_conn *conn_for(gt_web_server *server, int fd)
{
    /* Invariant: slots 0..index-1 don't hold fd. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX; index++) {
        if (server->conns[index].fd == fd) {
            return &server->conns[index];
        }
    }
    return NULL;
}

unsigned gt_web_server_handle(gt_web_server *server, const struct pollfd *fds, size_t count,
                              uint64_t mono_now_us)
{
    unsigned events = 0;
    if (server == NULL) {
        return 0;
    }
    /* Invariant: fds[0..index) have been handled. */
    for (size_t index = 0; fds != NULL && index < count; index++) {
        if (fds[index].revents == 0) {
            continue;
        }
        if (fds[index].fd == server->listen_fd) {
            events |= accept_all(server, mono_now_us);
            continue;
        }
        gt_web_conn *conn = conn_for(server, fds[index].fd);
        if (conn == NULL) {
            continue;   /* closed earlier in this call */
        }
        if (!conn->writing) {
            events |= read_request(server, conn);
        }
        /* A freshly built reply is tried at once: it usually fits the socket. */
        if (conn->fd >= 0 && conn->writing) {
            events |= write_reply(server, conn);
        }
    }
    /* Invariant: slots 0..index-1 past their deadline have been closed. */
    for (size_t index = 0; index < GT_WEB_CONN_MAX; index++) {
        gt_web_conn *conn = &server->conns[index];
        if (conn->fd >= 0 && mono_now_us > conn->deadline_us) {
            drop(conn);
            server->timeouts++;
            events |= GT_WEB_EV_TIMEOUT;
        }
    }
    return events;
}
