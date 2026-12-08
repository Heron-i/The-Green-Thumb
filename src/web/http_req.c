/* The dashboard's HTTP request parsing and response header (see http_req.h).
 *
 * Purpose: the only code that reads bytes from the network. It looks at
 * nothing but the request line, and matches the path against a fixed
 * table, so the worst a bad request can get is a 400 / 404 / 405 / 431. */
#include "http_req.h"

#include <stdio.h>
#include <string.h>

#define PATH_MAX_LEN 64   /* longer than any path in the table */

/* The fixed path table: every path the server answers. */
typedef struct {
    const char  *path;
    gt_web_route route;
} route_row;

static const route_row route_table[] = {
    { "/",            GT_WEB_ROUTE_INDEX },
    { "/index.html",  GT_WEB_ROUTE_INDEX },
    { "/app.js",      GT_WEB_ROUTE_APP_JS },
    { "/style.css",   GT_WEB_ROUTE_STYLE_CSS },
    { "/api/status",  GT_WEB_ROUTE_API_STATUS },
    { "/api/history", GT_WEB_ROUTE_API_HISTORY },
};

/* Where the headers end: the first blank line ("\r\n\r\n" or "\n\n"), or
 * NULL if it hasn't arrived. memmem isn't in POSIX, so scan by hand. */
static const char *headers_end(const char *request, size_t length)
{
    /* Invariant: no blank line ends before request + index. */
    for (size_t index = 0; index + 1u < length; index++) {
        if (request[index] == '\n' && request[index + 1u] == '\n') {
            return request + index;
        }
        if (index + 3u < length && memcmp(request + index, "\r\n\r\n", 4) == 0) {
            return request + index;
        }
    }
    return NULL;
}

/* The route for a path (query already cut off). */
static gt_web_route route_for(const char *path)
{
    /* Invariant: rows 0..row-1 didn't match. */
    for (size_t row = 0; row < sizeof route_table / sizeof route_table[0]; row++) {
        if (strcmp(path, route_table[row].path) == 0) {
            return route_table[row].route;
        }
    }
    return GT_WEB_ROUTE_NOT_FOUND;
}

gt_http_parse_result gt_http_parse(const char *request, size_t length, gt_web_route *route_out)
{
    if (request == NULL || route_out == NULL) {
        return GT_HTTP_PARSE_BAD;
    }
    if (headers_end(request, length) == NULL) {
        return length >= GT_HTTP_REQ_MAX ? GT_HTTP_PARSE_TOO_BIG : GT_HTTP_PARSE_MORE;
    }
    /* The request line: METHOD SP TARGET SP VERSION, up to the first CR or LF. */
    size_t line_len = strcspn(request, "\r\n");   /* a blank line exists, so this stops in it */
    const char *line_end = request + line_len;
    const char *method_end = memchr(request, ' ', line_len);
    if (method_end == NULL) {
        return GT_HTTP_PARSE_BAD;
    }
    const char *target = method_end + 1;
    const char *target_end = memchr(target, ' ', (size_t)(line_end - target));
    if (target_end == NULL || target_end == target || target[0] != '/') {
        return GT_HTTP_PARSE_BAD;
    }
    const char *version = target_end + 1;
    size_t version_len = (size_t)(line_end - version);
    if (version_len < 7u || memcmp(version, "HTTP/1.", 7) != 0) {
        return GT_HTTP_PARSE_BAD;
    }
    size_t method_len = (size_t)(method_end - request);
    if (method_len != 3u || memcmp(request, "GET", 3) != 0) {
        *route_out = GT_WEB_ROUTE_BAD_METHOD;
        return GT_HTTP_PARSE_DONE;
    }
    /* The path is the target up to any '?'. */
    size_t path_len = strcspn(target, "? ");
    if (target + path_len > target_end) {
        path_len = (size_t)(target_end - target);
    }
    if (path_len >= PATH_MAX_LEN) {
        *route_out = GT_WEB_ROUTE_NOT_FOUND;
        return GT_HTTP_PARSE_DONE;
    }
    char path[PATH_MAX_LEN];
    memcpy(path, target, path_len);
    path[path_len] = '\0';
    *route_out = route_for(path);
    return GT_HTTP_PARSE_DONE;
}

const char *gt_web_route_file(gt_web_route route)
{
    switch (route) {
    case GT_WEB_ROUTE_INDEX:     return "index.html";
    case GT_WEB_ROUTE_APP_JS:    return "app.js";
    case GT_WEB_ROUTE_STYLE_CSS: return "style.css";
    default:                     return NULL;
    }
}

const char *gt_web_route_type(gt_web_route route)
{
    switch (route) {
    case GT_WEB_ROUTE_INDEX:       return "text/html; charset=utf-8";
    case GT_WEB_ROUTE_APP_JS:      return "text/javascript; charset=utf-8";
    case GT_WEB_ROUTE_STYLE_CSS:   return "text/css; charset=utf-8";
    case GT_WEB_ROUTE_API_STATUS:
    case GT_WEB_ROUTE_API_HISTORY: return "application/json";
    default:                       return "text/plain; charset=utf-8";
    }
}

const char *gt_http_reason(int status_code)
{
    switch (status_code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "Unknown";
    }
}

gt_status gt_http_header(char *out, size_t out_size, int status_code, const char *content_type,
                         size_t content_length, size_t *len_out)
{
    if (out == NULL || out_size == 0 || content_type == NULL || len_out == NULL) {
        return GT_ERR_INVAL;
    }
    int written = snprintf(out, out_size, "HTTP/1.0 %d %s\r\nContent-Type: %s\r\n"
                           "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n", status_code, gt_http_reason(status_code),
                           content_type, content_length);
    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return GT_ERR_FULL;
    }
    *len_out = (size_t)written;
    return GT_OK;
}
