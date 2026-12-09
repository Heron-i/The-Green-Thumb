/* Unit tests for the dashboard's HTTP request parsing and response header
 * (src/web/http_req.c): gt_http_parse, gt_http_parse_request,
 * gt_web_route_file, gt_web_route_type and gt_http_header.
 *
 * Purpose: this is the code a stranger's bytes reach first, so prove it
 * routes only the fixed list of paths, refuses other methods, malformed
 * and oversized requests, waits for a request split across reads, finds a
 * POST's body only through a checked Content-Length, and writes a correct
 * header. Implements HTP-01 through HTP-11.
 *
 * What these tests cannot prove: how a real browser's request looks. The
 * on-Pi check (phone opens the page) covers that. */
#include <string.h>

#include "check.h"
#include "http_req.h"

/* Parse a whole NUL-terminated request; the route goes to *route_out. */
static gt_http_parse_result parse_text(const char *request, gt_web_route *route_out)
{
    return gt_http_parse(request, strlen(request), route_out);
}

/* The route a complete GET for `path` gets (NOT_FOUND if it didn't parse). */
static gt_web_route route_of(const char *path)
{
    char request[512];
    snprintf(request, sizeof request, "GET %s HTTP/1.1\r\nHost: plantpi.local:8080\r\n\r\n", path);
    gt_web_route route = GT_WEB_ROUTE_NOT_FOUND;
    if (parse_text(request, &route) != GT_HTTP_PARSE_DONE) {
        return GT_WEB_ROUTE_BAD_METHOD;   /* never a GET answer, so the CHECK fails */
    }
    return route;
}

/* ---- HTP-01: each page and API path has its route; a query is ignored ---- */
static void test_htp01_known_paths_route(void)
{
    CHECK_EQ(route_of("/"), GT_WEB_ROUTE_INDEX);
    CHECK_EQ(route_of("/index.html"), GT_WEB_ROUTE_INDEX);
    CHECK_EQ(route_of("/app.js"), GT_WEB_ROUTE_APP_JS);
    CHECK_EQ(route_of("/style.css"), GT_WEB_ROUTE_STYLE_CSS);
    CHECK_EQ(route_of("/api/status"), GT_WEB_ROUTE_API_STATUS);
    CHECK_EQ(route_of("/api/status?t=1733650000"), GT_WEB_ROUTE_API_STATUS);
    CHECK_EQ(route_of("/api/history"), GT_WEB_ROUTE_API_HISTORY);
}

/* ---- HTP-02: any other path is not found, ".." included ----
 * The list is fixed, so a path can never reach a file outside it. */
static void test_htp02_other_paths_not_found(void)
{
    CHECK_EQ(route_of("/favicon.ico"), GT_WEB_ROUTE_NOT_FOUND);
    CHECK_EQ(route_of("/../etc/passwd"), GT_WEB_ROUTE_NOT_FOUND);
    CHECK_EQ(route_of("/web/../index.html"), GT_WEB_ROUTE_NOT_FOUND);
    CHECK_EQ(route_of("/api/status/extra"), GT_WEB_ROUTE_NOT_FOUND);
    CHECK_EQ(route_of("/APP.JS"), GT_WEB_ROUTE_NOT_FOUND);
    CHECK(gt_web_route_file(GT_WEB_ROUTE_NOT_FOUND) == NULL);
}

/* ---- HTP-03: a method other than GET is refused ---- */
static void test_htp03_only_get(void)
{
    gt_web_route route = GT_WEB_ROUTE_INDEX;
    CHECK_EQ(parse_text("POST /api/status HTTP/1.1\r\nContent-Length: 0\r\n\r\n", &route),
             GT_HTTP_PARSE_DONE);
    CHECK_EQ(route, GT_WEB_ROUTE_BAD_METHOD);
    route = GT_WEB_ROUTE_INDEX;
    CHECK_EQ(parse_text("DELETE / HTTP/1.0\r\n\r\n", &route), GT_HTTP_PARSE_DONE);
    CHECK_EQ(route, GT_WEB_ROUTE_BAD_METHOD);
}

/* ---- HTP-04: a request without its blank line yet waits for more ----
 * TCP may hand a request over in pieces. A bare "\n\n" end also counts. */
static void test_htp04_partial_waits(void)
{
    gt_web_route route = GT_WEB_ROUTE_NOT_FOUND;
    CHECK_EQ(parse_text("", &route), GT_HTTP_PARSE_MORE);
    CHECK_EQ(parse_text("GET /app.js HT", &route), GT_HTTP_PARSE_MORE);
    CHECK_EQ(parse_text("GET /app.js HTTP/1.1\r\nHost: x\r\n", &route), GT_HTTP_PARSE_MORE);
    CHECK_EQ(parse_text("GET /app.js HTTP/1.0\n\n", &route), GT_HTTP_PARSE_DONE);
    CHECK_EQ(route, GT_WEB_ROUTE_APP_JS);
}

/* ---- HTP-05: malformed request lines are bad requests ---- */
static void test_htp05_malformed_is_bad(void)
{
    gt_web_route route = GT_WEB_ROUTE_INDEX;
    CHECK_EQ(parse_text("GARBAGE\r\n\r\n", &route), GT_HTTP_PARSE_BAD);
    CHECK_EQ(parse_text("GET /\r\n\r\n", &route), GT_HTTP_PARSE_BAD);            /* no version */
    CHECK_EQ(parse_text("GET / FTP/1.0\r\n\r\n", &route), GT_HTTP_PARSE_BAD);    /* not HTTP */
    CHECK_EQ(parse_text("GET  / HTTP/1.0\r\n\r\n", &route), GT_HTTP_PARSE_BAD);  /* empty path */
    CHECK_EQ(parse_text("GET index.html HTTP/1.0\r\n\r\n", &route), GT_HTTP_PARSE_BAD);
    CHECK_EQ(gt_http_parse(NULL, 4, &route), GT_HTTP_PARSE_BAD);
    CHECK_EQ(gt_http_parse("GET / HTTP/1.0\r\n\r\n", 18, NULL), GT_HTTP_PARSE_BAD);
}

/* ---- HTP-06: GT_HTTP_REQ_MAX bytes with no end is too big ---- */
static void test_htp06_oversized_is_too_big(void)
{
    static char request[GT_HTTP_REQ_MAX];
    memset(request, 'a', sizeof request);
    memcpy(request, "GET / HTTP/1.1\r\nX: ", 19);
    gt_web_route route = GT_WEB_ROUTE_INDEX;
    CHECK_EQ(gt_http_parse(request, sizeof request - 1u, &route), GT_HTTP_PARSE_MORE);
    CHECK_EQ(gt_http_parse(request, sizeof request, &route), GT_HTTP_PARSE_TOO_BIG);
}

/* ---- HTP-07: the response header and content types are exact ---- */
static void test_htp07_header_and_types(void)
{
    char header[256];
    size_t length = 0;
    CHECK_EQ(gt_http_header(header, sizeof header, 200, "application/json", 12, &length), GT_OK);
    const char *expected = "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
                           "Content-Length: 12\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n";
    CHECK(strcmp(header, expected) == 0);
    CHECK_EQ(length, strlen(expected));
    CHECK_EQ(gt_http_header(header, 20, 200, "text/plain", 0, &length), GT_ERR_FULL);
    CHECK_EQ(header[0], '\0');
    CHECK_EQ(gt_http_header(NULL, 20, 200, "text/plain", 0, &length), GT_ERR_INVAL);

    CHECK(strcmp(gt_http_reason(404), "Not Found") == 0);
    CHECK(strcmp(gt_http_reason(405), "Method Not Allowed") == 0);
    CHECK(strcmp(gt_web_route_file(GT_WEB_ROUTE_INDEX), "index.html") == 0);
    CHECK(strcmp(gt_web_route_file(GT_WEB_ROUTE_APP_JS), "app.js") == 0);
    CHECK(gt_web_route_file(GT_WEB_ROUTE_API_STATUS) == NULL);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_INDEX), "text/html; charset=utf-8") == 0);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_APP_JS), "text/javascript; charset=utf-8") == 0);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_STYLE_CSS), "text/css; charset=utf-8") == 0);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_API_HISTORY), "application/json") == 0);
}

/* Parse a whole NUL-terminated request into *parsed. */
static gt_http_parse_result parse_full(const char *request, gt_http_request *parsed)
{
    return gt_http_parse_request(request, strlen(request), parsed);
}

/* ---- HTP-08: GET /api/plant reads it, POST /api/plant saves with its body ---- */
static void test_htp08_plant_routes(void)
{
    CHECK_EQ(route_of("/api/plant"), GT_WEB_ROUTE_API_PLANT);
    gt_http_request parsed;
    const char *post = "POST /api/plant HTTP/1.1\r\nHost: x\r\n"
                       "Content-Type: application/x-www-form-urlencoded\r\n"
                       "Content-Length: 13\r\n\r\nname=Fern&a=1";
    CHECK_EQ(parse_full(post, &parsed), GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.route, GT_WEB_ROUTE_API_PLANT_SAVE);
    CHECK_EQ(parsed.body_len, 13);
    CHECK(parsed.body != NULL && memcmp(parsed.body, "name=Fern&a=1", 13) == 0);
    CHECK(parse_full("GET /app.js HTTP/1.0\r\n\r\n", &parsed) == GT_HTTP_PARSE_DONE
          && parsed.route == GT_WEB_ROUTE_APP_JS && parsed.body_len == 0);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_API_PLANT), "application/json") == 0);
    CHECK(strcmp(gt_web_route_type(GT_WEB_ROUTE_API_PLANT_SAVE), "application/json") == 0);
}

/* ---- HTP-09: a POST waits for its whole body; bytes past it are ignored ---- */
static void test_htp09_post_waits_for_body(void)
{
    gt_http_request parsed;
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\ncontent-length: 9\r\n\r\nname=", &parsed),
             GT_HTTP_PARSE_MORE);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.0\ncontent-length:  9\n\nname=Ivy&junk",
                        &parsed), GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.body_len, 9);
    CHECK(memcmp(parsed.body, "name=Ivy&", 9) == 0);
}

/* ---- HTP-10: a POST without a sane Content-Length is refused ---- */
static void test_htp10_post_length_checked(void)
{
    gt_http_request parsed;
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\n\r\nname=Ivy", &parsed), GT_HTTP_PARSE_BAD);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\nContent-Length: ten\r\n\r\n", &parsed),
             GT_HTTP_PARSE_BAD);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\nContent-Length: -1\r\n\r\n", &parsed),
             GT_HTTP_PARSE_BAD);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\nContent-Length: 513\r\n\r\n", &parsed),
             GT_HTTP_PARSE_BODY_TOO_BIG);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\nContent-Length: 99999999999999999999\r\n\r\n",
                        &parsed), GT_HTTP_PARSE_BODY_TOO_BIG);
    CHECK_EQ(parse_full("POST /api/plant HTTP/1.1\r\nX-Content-Length: 3\r\n\r\nabc", &parsed),
             GT_HTTP_PARSE_BAD);
    CHECK(strcmp(gt_http_reason(413), "Content Too Large") == 0);
    CHECK_EQ(gt_http_parse_request("GET / HTTP/1.0\r\n\r\n", 18, NULL), GT_HTTP_PARSE_BAD);
}

/* ---- HTP-11: each path answers only its own method ---- */
static void test_htp11_method_per_path(void)
{
    gt_http_request parsed;
    CHECK_EQ(parse_full("POST /api/status HTTP/1.1\r\nContent-Length: 0\r\n\r\n", &parsed),
             GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.route, GT_WEB_ROUTE_BAD_METHOD);
    CHECK_EQ(parse_full("POST /nope HTTP/1.1\r\nContent-Length: 0\r\n\r\n", &parsed),
             GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.route, GT_WEB_ROUTE_NOT_FOUND);
    CHECK_EQ(parse_full("PUT /api/plant HTTP/1.1\r\nContent-Length: 0\r\n\r\n", &parsed),
             GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.route, GT_WEB_ROUTE_BAD_METHOD);
    CHECK_EQ(parse_full("POSTX /api/plant HTTP/1.1\r\nContent-Length: 0\r\n\r\n", &parsed),
             GT_HTTP_PARSE_DONE);
    CHECK_EQ(parsed.route, GT_WEB_ROUTE_BAD_METHOD);
}

static const test_case_t tests[] = {
    {"HTP-01", "each page and API path has its route", test_htp01_known_paths_route},
    {"HTP-02", "other paths are not found, .. included", test_htp02_other_paths_not_found},
    {"HTP-03", "a method other than GET is refused", test_htp03_only_get},
    {"HTP-04", "a request with no blank line waits", test_htp04_partial_waits},
    {"HTP-05", "malformed request lines are bad", test_htp05_malformed_is_bad},
    {"HTP-06", "2048 bytes with no end is too big", test_htp06_oversized_is_too_big},
    {"HTP-07", "the header and content types are exact", test_htp07_header_and_types},
    {"HTP-08", "GET reads and POST saves /api/plant", test_htp08_plant_routes},
    {"HTP-09", "a POST waits for its whole body", test_htp09_post_waits_for_body},
    {"HTP-10", "a POST needs a sane Content-Length", test_htp10_post_length_checked},
    {"HTP-11", "each path answers only its method", test_htp11_method_per_path},
};

int main(void)
{
    return RUN_TESTS(tests);
}
