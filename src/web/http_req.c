/* The dashboard's HTTP request parsing and response header (see http_req.h).
 *
 * Purpose: the only code that reads bytes from the network. It looks at
 * the request line, and for a POST the Content-Length header, and matches
 * the method and path against a fixed table, so the worst a bad request
 * can get is a 400 / 404 / 405 / 413 / 431. */
#include "http_req.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define PATH_MAX_LEN 64           /* longer than any path in the table */
#define LENGTH_DIGITS_MAX 6u      /* more digits than this is far over GT_HTTP_BODY_MAX */

/* The methods the table uses. */
typedef enum { METHOD_GET = 0, METHOD_POST, METHOD_OTHER } http_method;

/* The fixed path table: every method and path the server answers. */
typedef struct {
    http_method  method;
    const char  *path;
    gt_web_route route;
} route_row;

static const route_row route_table[] = {
    { METHOD_GET,  "/",            GT_WEB_ROUTE_INDEX },
    { METHOD_GET,  "/index.html",  GT_WEB_ROUTE_INDEX },
    { METHOD_GET,  "/app.js",      GT_WEB_ROUTE_APP_JS },
    { METHOD_GET,  "/style.css",   GT_WEB_ROUTE_STYLE_CSS },
    { METHOD_GET,  "/api/status",  GT_WEB_ROUTE_API_STATUS },
    { METHOD_GET,  "/api/history", GT_WEB_ROUTE_API_HISTORY },
    { METHOD_GET,  "/api/plant",   GT_WEB_ROUTE_API_PLANT },
    { METHOD_POST, "/api/plant",   GT_WEB_ROUTE_API_PLANT_SAVE },
};

/* Where the headers end: the first blank line ("\r\n\r\n" or "\n\n"), or
 * NULL if it hasn't arrived. *separator_len_out gets the blank line's
 * length (4 or 2), so the body starts that far past the result. memmem
 * isn't in POSIX, so scan by hand. */
static const char *headers_end(const char *request, size_t length, size_t *separator_len_out)
{
    /* Invariant: no blank line ends before request + index. */
    for (size_t index = 0; index + 1u < length; index++) {
        if (request[index] == '\n' && request[index + 1u] == '\n') {
            *separator_len_out = 2u;
            return request + index;
        }
        if (index + 3u < length && memcmp(request + index, "\r\n\r\n", 4) == 0) {
            *separator_len_out = 4u;
            return request + index;
        }
    }
    return NULL;
}

/* The route for a method and path (query already cut off): NOT_FOUND for
 * a path not in the table, BAD_METHOD for one the method doesn't fit. */
static gt_web_route route_for(http_method method, const char *path)
{
    int path_known = 0;
    /* Invariant: rows 0..row-1 didn't match both method and path. */
    for (size_t row = 0; row < sizeof route_table / sizeof route_table[0]; row++) {
        if (strcmp(path, route_table[row].path) != 0) {
            continue;
        }
        path_known = 1;
        if (route_table[row].method == method) {
            return route_table[row].route;
        }
    }
    return path_known ? GT_WEB_ROUTE_BAD_METHOD : GT_WEB_ROUTE_NOT_FOUND;
}

/* 1 if line[0..line_len) starts with `name` (lower case), any case. */
static int starts_with_nocase(const char *line, size_t line_len, const char *name)
{
    size_t name_len = strlen(name);
    if (line_len < name_len) {
        return 0;
    }
    /* Invariant: line[0..index) matches name[0..index), ignoring case. */
    for (size_t index = 0; index < name_len; index++) {
        if (tolower((unsigned char)line[index]) != name[index]) {
            return 0;
        }
    }
    return 1;
}

/* The Content-Length among the header lines in [headers, headers_stop).
 *   GT_HTTP_PARSE_DONE          *length_out set
 *   GT_HTTP_PARSE_BAD           missing, or not a plain number
 *   GT_HTTP_PARSE_BODY_TOO_BIG  over GT_HTTP_BODY_MAX */
static gt_http_parse_result content_length(const char *headers, const char *headers_stop,
                                           size_t *length_out)
{
    const char *line = headers;
    /* Invariant: no line before `line` was a Content-Length header. */
    while (line < headers_stop) {
        const char *newline = memchr(line, '\n', (size_t)(headers_stop - line));
        const char *line_end = newline != NULL ? newline : headers_stop;
        size_t line_len = (size_t)(line_end - line);
        if (starts_with_nocase(line, line_len, "content-length:")) {
            const char *cursor = line + strlen("content-length:");
            cursor += strspn(cursor, " \t");
            size_t digits = 0;
            size_t value = 0;
            /* Invariant: value is the number in cursor[0..digits). */
            while (cursor + digits < line_end && isdigit((unsigned char)cursor[digits])) {
                if (digits < LENGTH_DIGITS_MAX) {
                    value = value * 10u + (size_t)(cursor[digits] - '0');
                }
                digits++;
            }
            const char *rest = cursor + digits;
            rest += strspn(rest, " \t\r");
            if (digits == 0 || rest < line_end) {
                return GT_HTTP_PARSE_BAD;
            }
            if (digits > LENGTH_DIGITS_MAX || value > GT_HTTP_BODY_MAX) {
                return GT_HTTP_PARSE_BODY_TOO_BIG;
            }
            *length_out = value;
            return GT_HTTP_PARSE_DONE;
        }
        line = line_end + 1;
    }
    return GT_HTTP_PARSE_BAD;
}

gt_http_parse_result gt_http_parse(const char *request, size_t length, gt_web_route *route_out)
{
    if (route_out == NULL) {
        return GT_HTTP_PARSE_BAD;
    }
    gt_http_request parsed;
    gt_http_parse_result result = gt_http_parse_request(request, length, &parsed);
    if (result == GT_HTTP_PARSE_DONE) {
        *route_out = parsed.route;
    }
    return result;
}

gt_http_parse_result gt_http_parse_request(const char *request, size_t length,
                                           gt_http_request *parsed_out)
{
    if (request == NULL || parsed_out == NULL) {
        return GT_HTTP_PARSE_BAD;
    }
    size_t separator_len = 0;
    const char *blank_line = headers_end(request, length, &separator_len);
    if (blank_line == NULL) {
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
    gt_http_request parsed = { .route = GT_WEB_ROUTE_NOT_FOUND, .body = NULL, .body_len = 0 };
    size_t method_len = (size_t)(method_end - request);
    http_method method = METHOD_OTHER;
    if (method_len == 3u && memcmp(request, "GET", 3) == 0) {
        method = METHOD_GET;
    } else if (method_len == 4u && memcmp(request, "POST", 4) == 0) {
        method = METHOD_POST;
    }
    if (method == METHOD_OTHER) {
        parsed.route = GT_WEB_ROUTE_BAD_METHOD;
        *parsed_out = parsed;
        return GT_HTTP_PARSE_DONE;
    }
    /* The path is the target up to any '?'. */
    size_t path_len = strcspn(target, "? ");
    if (target + path_len > target_end) {
        path_len = (size_t)(target_end - target);
    }
    if (path_len >= PATH_MAX_LEN) {
        *parsed_out = parsed;   /* NOT_FOUND */
        return GT_HTTP_PARSE_DONE;
    }
    char path[PATH_MAX_LEN];
    memcpy(path, target, path_len);
    path[path_len] = '\0';
    parsed.route = route_for(method, path);
    if (parsed.route == GT_WEB_ROUTE_API_PLANT_SAVE) {
        /* The one route with a body: it is complete once Content-Length
         * bytes have arrived after the blank line. */
        size_t body_len = 0;
        gt_http_parse_result length_result = content_length(line_end, blank_line, &body_len);
        if (length_result != GT_HTTP_PARSE_DONE) {
            return length_result;
        }
        size_t header_bytes = (size_t)(blank_line - request) + separator_len;
        if (header_bytes + body_len > GT_HTTP_REQ_MAX) {
            return GT_HTTP_PARSE_TOO_BIG;
        }
        if (length < header_bytes + body_len) {
            return GT_HTTP_PARSE_MORE;
        }
        parsed.body = request + header_bytes;
        parsed.body_len = body_len;
    }
    *parsed_out = parsed;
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
    case GT_WEB_ROUTE_API_HISTORY:
    case GT_WEB_ROUTE_API_PLANT:
    case GT_WEB_ROUTE_API_PLANT_SAVE: return "application/json";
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
    case 413: return "Content Too Large";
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
