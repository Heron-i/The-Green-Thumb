#ifndef HTTP_REQ_H
#define HTTP_REQ_H

#include <stddef.h>
#include "ipc.h"

/* The dashboard's tiny HTTP: read a request, pick what to send back, write
 * the response header.
 *
 * Purpose: keep the parsing (the part a stranger's bytes reach) pure and
 * tested, apart from the sockets in web_server.c. Only what the page needs:
 *   - GET and POST only, and each path answers just one of them (the
 *     route table); a wrong method is answered 405.
 *   - The path is matched against a fixed list (gt_web_route), so no
 *     request can name a file of its own choosing: "/../etc/passwd" is
 *     simply not on the list (404). A "?query" is ignored, so the page can
 *     add one to defeat caches.
 *   - Headers are read only to find where they end and, for a POST, its
 *     Content-Length. A POST must have one, of at most GT_HTTP_BODY_MAX
 *     bytes, and is complete once that many body bytes have arrived
 *     (anything after them is ignored). A GET has no body.
 *   - Every response is HTTP/1.0 with "Connection: close": one request per
 *     connection, so there is no keep-alive state to get wrong.
 * Pure: no sockets, no files. */

#define GT_HTTP_REQ_MAX  2048u  /* a request (line + headers + body) larger than this is refused */
#define GT_HTTP_BODY_MAX 512u   /* a POST body larger than this is refused (413) */

typedef enum {
    GT_HTTP_PARSE_MORE = 0,     /* no blank line (or not all the body) yet: read more */
    GT_HTTP_PARSE_DONE,         /* the route (and body) are set */
    GT_HTTP_PARSE_BAD,          /* not an HTTP request line, or a POST with no
                                 * sane Content-Length: answer 400 */
    GT_HTTP_PARSE_TOO_BIG,      /* GT_HTTP_REQ_MAX bytes and still no end: answer 431 */
    GT_HTTP_PARSE_BODY_TOO_BIG  /* Content-Length over GT_HTTP_BODY_MAX: answer 413 */
} gt_http_parse_result;

typedef enum {
    GT_WEB_ROUTE_INDEX = 0,     /* GET "/" and "/index.html" */
    GT_WEB_ROUTE_APP_JS,        /* GET "/app.js" */
    GT_WEB_ROUTE_STYLE_CSS,     /* GET "/style.css" */
    GT_WEB_ROUTE_API_STATUS,    /* GET "/api/status" */
    GT_WEB_ROUTE_API_HISTORY,   /* GET "/api/history" */
    GT_WEB_ROUTE_API_PLANT,     /* GET "/api/plant": the profile and 7-day report */
    GT_WEB_ROUTE_API_PLANT_SAVE,/* POST "/api/plant": save a new plant (form body) */
    GT_WEB_ROUTE_NOT_FOUND,     /* anything else: 404 */
    GT_WEB_ROUTE_BAD_METHOD     /* a method the path doesn't answer: 405 */
} gt_web_route;

/* A parsed request. `body` points into the caller's request bytes (so it
 * is valid only as long as they are); NULL and 0 when there is none. */
typedef struct {
    gt_web_route route;
    const char  *body;
    size_t       body_len;
} gt_http_request;

/* Look at the first `length` bytes received; on GT_HTTP_PARSE_DONE,
 * *parsed_out is set. NULL request or parsed_out is GT_HTTP_PARSE_BAD. */
gt_http_parse_result gt_http_parse_request(const char *request, size_t length,
                                           gt_http_request *parsed_out);

/* The same, keeping only the route. NULL request or route_out is
 * GT_HTTP_PARSE_BAD. */
gt_http_parse_result gt_http_parse(const char *request, size_t length, gt_web_route *route_out);

/* The file a static route serves from the web folder ("index.html",
 * "app.js", "style.css"), or NULL for the others. */
const char *gt_web_route_file(gt_web_route route);

/* The Content-Type for a route ("text/html; charset=utf-8", ...). The API
 * routes are "application/json"; errors are "text/plain; charset=utf-8". */
const char *gt_web_route_type(gt_web_route route);

/* The reason phrase for a status code ("OK", "Not Found", ...). */
const char *gt_http_reason(int status_code);

/* Write the response header (status line, Content-Type, Content-Length,
 * Cache-Control: no-store, Connection: close, blank line) into out.
 *   GT_OK         *len_out = its length (NUL not counted)
 *   GT_ERR_FULL   it doesn't fit out_size (out holds "")
 *   GT_ERR_INVAL  NULL out, content_type or len_out, or out_size 0 */
gt_status gt_http_header(char *out, size_t out_size, int status_code, const char *content_type,
                         size_t content_length, size_t *len_out);

#endif
