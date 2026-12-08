#ifndef HTTP_REQ_H
#define HTTP_REQ_H

#include <stddef.h>
#include "ipc.h"

/* The dashboard's tiny HTTP: read a request, pick what to send back, write
 * the response header.
 *
 * Purpose: keep the parsing (the part a stranger's bytes reach) pure and
 * tested, apart from the sockets in web_server.c. Only what the page needs:
 *   - GET only; any other method is answered 405.
 *   - The path is matched against a fixed list (gt_web_route), so no
 *     request can name a file of its own choosing: "/../etc/passwd" is
 *     simply not on the list (404). A "?query" is ignored, so the page can
 *     add one to defeat caches.
 *   - Headers are read only to find where they end; there is no body.
 *   - Every response is HTTP/1.0 with "Connection: close": one request per
 *     connection, so there is no keep-alive state to get wrong.
 * Pure: no sockets, no files. */

#define GT_HTTP_REQ_MAX 2048u   /* a request (line + headers) larger than this is refused */

typedef enum {
    GT_HTTP_PARSE_MORE = 0,     /* no blank line yet: read more */
    GT_HTTP_PARSE_DONE,         /* *route_out is set */
    GT_HTTP_PARSE_BAD,          /* not an HTTP request line: answer 400 */
    GT_HTTP_PARSE_TOO_BIG       /* GT_HTTP_REQ_MAX bytes and still no end: answer 431 */
} gt_http_parse_result;

typedef enum {
    GT_WEB_ROUTE_INDEX = 0,     /* "/" and "/index.html" */
    GT_WEB_ROUTE_APP_JS,        /* "/app.js" */
    GT_WEB_ROUTE_STYLE_CSS,     /* "/style.css" */
    GT_WEB_ROUTE_API_STATUS,    /* "/api/status" */
    GT_WEB_ROUTE_API_HISTORY,   /* "/api/history" */
    GT_WEB_ROUTE_NOT_FOUND,     /* anything else: 404 */
    GT_WEB_ROUTE_BAD_METHOD     /* not GET: 405 */
} gt_web_route;

/* Look at the first `length` bytes received. NULL request or route_out is
 * GT_HTTP_PARSE_BAD. */
gt_http_parse_result gt_http_parse(const char *request, size_t length, gt_web_route *route_out);

/* The file a static route serves from the web folder ("index.html",
 * "app.js", "style.css"), or NULL for the others. */
const char *gt_web_route_file(gt_web_route route);

/* The Content-Type for a route ("text/html; charset=utf-8", ...). The JSON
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
