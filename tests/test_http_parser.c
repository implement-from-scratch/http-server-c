/* Unit tests for src/http_parser.c. */
#include "check.h"
#include "http_parser.h"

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
    CHECK(parse(text, &req) == PARSE_OK);
    CHECK(req.method == HTTP_GET);
    CHECK(req.target_len == 11 && memcmp(req.target, "/index.html", 11) == 0);
    CHECK(req.minor_version == 1);
    CHECK(req.num_headers == 2);
    CHECK(req.head_length == strlen(text));
    CHECK(req.keep_alive);
    const http_header_t *accept = http_find_header(&req, "accept");
    CHECK(accept && accept->value_len == 3 && memcmp(accept->value, "*/*", 3) == 0);
}

static void test_incomplete_until_blank_line(void)
{
    http_request_t req;
    const char *text = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    size_t len = strlen(text);
    for (size_t i = 0; i < len; i++) {
        CHECK(http_parse_request(text, i, &req) == PARSE_INCOMPLETE);
    }
    CHECK(http_parse_request(text, len, &req) == PARSE_OK);
}

static void test_pipelined_requests(void)
{
    http_request_t req;
    const char *text = "GET /a HTTP/1.1\r\nHost: x\r\n\r\nGET /b HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(parse(text, &req) == PARSE_OK);
    CHECK(memcmp(req.target, "/a", 2) == 0);
    const char *second = text + req.head_length;
    CHECK(http_parse_request(second, strlen(second), &req) == PARSE_OK);
    CHECK(memcmp(req.target, "/b", 2) == 0);
}

static void test_value_whitespace_trimmed(void)
{
    http_request_t req;
    CHECK(parse("GET / HTTP/1.1\r\nHost:   spaced.example \t\r\n\r\n", &req) == PARSE_OK);
    const http_header_t *host = http_find_header(&req, "HOST");
    CHECK(host && host->value_len == 14 && memcmp(host->value, "spaced.example", 14) == 0);
}

static void test_keep_alive_rules(void)
{
    http_request_t req;
    CHECK(parse("GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", &req) == PARSE_OK);
    CHECK(!req.keep_alive);
    CHECK(parse("GET / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade, CLOSE\r\n\r\n", &req) ==
          PARSE_OK);
    CHECK(!req.keep_alive);
    CHECK(parse("GET / HTTP/1.0\r\n\r\n", &req) == PARSE_OK);
    CHECK(!req.keep_alive);
    CHECK(parse("GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", &req) == PARSE_OK);
    CHECK(req.keep_alive);
}

static void test_methods(void)
{
    http_request_t req;
    CHECK(parse("HEAD / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK && req.method == HTTP_HEAD);
    CHECK(parse("POST / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK &&
          req.method == HTTP_OTHER_METHOD);
    CHECK(parse("BREW / HTTP/1.1\r\nHost: x\r\n\r\n", &req) == PARSE_OK &&
          req.method == HTTP_UNKNOWN_METHOD);
}

static void test_body_length(void)
{
    http_request_t req;
    CHECK(parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 12\r\n\r\n", &req) == PARSE_OK);
    CHECK(req.content_length == 12);
    CHECK(error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 12a\r\n\r\n") == 400);
    CHECK(error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n") ==
          400);
    CHECK(
        error_of("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 99999999999999999999999\r\n\r\n") ==
        413);
    CHECK(error_of("GET / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n") == 501);
}

static void test_malformed(void)
{
    CHECK(error_of("GET / HTTP/1.1\r\n\r\n") == 400);                       /* no Host in 1.1 */
    CHECK(error_of("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n") == 400); /* two Hosts */
    CHECK(error_of("GET  / HTTP/1.1\r\nHost: x\r\n\r\n") == 400);           /* double space */
    CHECK(error_of("GET / HTTP/1.1 \r\nHost: x\r\n\r\n") == 400);           /* trailing space */
    CHECK(error_of("GET / HTTX/1.1\r\nHost: x\r\n\r\n") == 400);
    CHECK(error_of("GET / HTTP/2.0\r\nHost: x\r\n\r\n") == 505);
    CHECK(error_of("GET / HTTP/1.1\r\nHost : x\r\n\r\n") == 400);           /* space before colon */
    CHECK(error_of("GET / HTTP/1.1\r\nHost: x\r\n folded\r\n\r\n") == 400); /* obs-fold */
    CHECK(error_of("GET / HTTP/1.1\r\nHost: x\nX: y\r\n\r\n") == 400);      /* bare LF */
    CHECK(error_of("GET / HTTP/1.1\r\nHost: a\x01b\r\n\r\n") == 400);       /* control character */
}

static void test_limits(void)
{
    static char buf[HTTP_MAX_HEAD_BYTES * 2];

    /* A target longer than the limit, before the request is even complete. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET /");
    memset(buf + 5, 'a', HTTP_MAX_TARGET + 100);
    http_request_t req;
    CHECK(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 414);

    /* Headers that never end. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET / HTTP/1.1\r\nHost: x\r\nX-Big: ");
    size_t used = strlen(buf);
    memset(buf + used, 'b', HTTP_MAX_HEAD_BYTES);
    CHECK(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 431);

    /* Too many header fields. */
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "GET / HTTP/1.1\r\nHost: x\r\n");
    for (int i = 0; i < HTTP_MAX_HEADERS; i++) {
        strcat(buf, "X: y\r\n");
    }
    strcat(buf, "\r\n");
    CHECK(http_parse_request(buf, strlen(buf), &req) == PARSE_ERROR && req.error_status == 431);
}

static void test_leading_empty_lines(void)
{
    http_request_t req;
    const char *text = "\r\n\r\nGET / HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(parse(text, &req) == PARSE_OK);
    CHECK(req.head_length == strlen(text));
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
