/* Unit tests for src/http_parser.c. */
#include "http_parser.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static parse_status_t parse(const char *text, http_request_t *req)
{
    return http_parse_request(text, strlen(text), req);
}

static int error_of(const char *text)
{
    http_request_t req;
    parse_status_t status = parse(text, &req);
    return status == PARSE_ERROR ? req.error_status : 0;
}

static void test_simple_get(void)
{
    http_request_t req;
    const char *text = "GET /index.html HTTP/1.1\r\nHost: example\r\nAccept: */*\r\n\r\n";
    assert(parse(text, &req) == PARSE_OK);
    assert(req.method == HTTP_GET);
    assert(req.target_len == 11 && memcmp(req.target, "/index.html", 11) == 0);
    assert(req.minor_version == 1);
    assert(req.num_headers == 2);
    assert(req.head_length == strlen(text));
    assert(req.keep_alive);
    const http_header_t *accept = http_find_header(&req, "accept");
    assert(accept && accept->value_len == 3 && memcmp(accept->value, "*/*", 3) == 0);
}

static void test_incomplete_until_blank_line(void)
{
    http_request_t req;
    const char *text = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    size_t len = strlen(text);
    for (size_t i = 0; i < len; i++) {
        assert(http_parse_request(text, i, &req) == PARSE_INCOMPLETE);
    }
    assert(http_parse_request(text, len, &req) == PARSE_OK);
}

static void test_pipelined_requests(void)
{
    http_request_t req;
    const char *text = "GET /a HTTP/1.1\r\nHost: x\r\n\r\nGET /b HTTP/1.1\r\nHost: x\r\n\r\n";
    assert(parse(text, &req) == PARSE_OK);
    assert(memcmp(req.target, "/a", 2) == 0);
    const char *second = text + req.head_length;
    assert(http_parse_request(second, strlen(second), &req) == PARSE_OK);
    assert(memcmp(req.target, "/b", 2) == 0);
}

static void test_value_whitespace_trimmed(void)
{
    http_request_t req;
    assert(parse("GET / HTTP/1.1\r\nHost:   spaced.example \t\r\n\r\n", &req) == PARSE_OK);
    const http_header_t *host = http_find_header(&req, "HOST");
    assert(host && host->value_len == 14 && memcmp(host->value, "spaced.example", 14) == 0);
}

static void test_keep_alive_rules(void)
{
    http_request_t req;
    assert(parse("GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &req) == PARSE_OK);
    assert(!req.keep_alive);
    assert(parse("GET / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade, CLOSE\r\n\r\n", &req) ==
           PARSE_OK);
    assert(!req.keep_alive);
    assert(parse("GET / HTTP/1.0\r\n\r\n", &req) == PARSE_OK);
    assert(!req.keep_alive);
    assert(parse("GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", &req) == PARSE_OK);
    assert(req.keep_alive);
}

static void test_methods(void)
{
    http_request_t req;
    assert(parse("HEAD / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK &&
           req.method == HTTP_HEAD);
    assert(parse("POST / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK &&
           req.method == HTTP_OTHER_METHOD);
    assert(parse("BREW / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK &&
           req.method == HTTP_UNKNOWN_METHOD);
}

static void test_body_length(void)
{
    http_request_t req;
    assert(parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 12\r\n\r\n", &req) == PARSE_OK);
    assert(req.content_length == 12);
    assert(error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 12a\r\n\r\n") == 400);
    assert(
        error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n") ==
        400);
    assert(
        error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 99999999999999999999999\r\n\r\n") ==
        413);
    assert(error_of("GET / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n") == 501);
}

static void test_malformed(void)
{
    assert(error_of("GET / HTTP/1.1\r\n\r\n") == 400);                       /* no Host in 1.1 */
    assert(error_of("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n") == 400); /* two Hosts */
    assert(error_of("GET  / HTTP/1.1\r\nHost: x\r\n\r\n") == 400);           /* double space */
    assert(error_of("GET / HTTP/1.1 \r\nHost: x\r\n\r\n") == 400);           /* trailing space */
    assert(error_of("GET / HTTX/1.1\r\nHost: x\r\n\r\n") == 400);
    assert(error_of("GET / HTTP/2.0\r\nHost: x\r\n\r\n") == 505);
    assert(error_of("GET / HTTP/1.1\r\nHost : x\r\n\r\n") == 400); /* space before colon */
    assert(error_of("GET / HTTP/1.1\r\nHost: x\r\n folded\r\n\r\n") == 400); /* obs-fold */
    assert(error_of("GET / HTTP/1.1\r\nHost: x\nX: y\r\n\r\n") == 400);      /* bare LF */
    assert(error_of("GET / HTTP/1.1\r\nHost: a\x01b\r\n\r\n") == 400);       /* control character */
}

static void test_limits(void)
{
    static char buf[HTTP_MAX_HEAD_BYTES * 2];

    /* A target longer than the limit, before the request is even complete. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET /");
    memset(buf + 5, 'a', HTTP_MAX_TARGET + 100);
    http_request_t req;
    assert(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 414);

    /* Headers that never end. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET / HTTP/1.1\r\nHost: x\r\nX-Big: ");
    size_t used = strlen(buf);
    memset(buf + used, 'b', HTTP_MAX_HEAD_BYTES);
    assert(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 431);

    /* Too many header fields. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET / HTTP/1.1\r\nHost: x\r\n");
    for (int i = 0; i < HTTP_MAX_HEADERS; i++) {
        strcat(buf, "X: y\r\n");
    }
    strcat(buf, "\r\n");
    assert(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 431);
}

static void test_leading_empty_lines(void)
{
    http_request_t req;
    const char *text = "\r\n\r\nGET / HTTP/1.1\r\nHost: x\r\n\r\n";
    assert(parse(text, &req) == PARSE_OK);
    assert(req.head_length == strlen(text));
}

int main(void)
{
    test_simple_get();
    test_incomplete_until_blank_line();
    test_pipelined_requests();
    test_value_whitespace_trimmed();
    test_keep_alive_rules();
    test_methods();
    test_body_length();
    test_malformed();
    test_limits();
    test_leading_empty_lines();
    printf("http_parser tests passed\n");
    return 0;
}
