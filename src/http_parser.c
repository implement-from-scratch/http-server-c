#include "http_parser.h"

#include <string.h>
#include <strings.h>

/* RFC 9110 token characters: allowed in methods and header names. */
static bool is_tchar(unsigned char c)
{
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    return c != '\0' && strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

/* Visible characters, space, and tab are allowed in header values. */
static bool is_field_char(unsigned char c)
{
    return c == '\t' || (c >= 0x20 && c != 0x7f);
}

static parse_status_t fail(http_request_t *req, int status)
{
    req->error_status = status;
    req->keep_alive = false;
    return PARSE_ERROR;
}

/* Returns the offset just past the first "\r\n\r\n" in buf, or 0 if none. */
static size_t find_head_end(const char *buf, size_t len)
{
    for (size_t i = 3; i < len; i++) {
        if (buf[i] == '\n' && buf[i - 1] == '\r' && buf[i - 2] == '\n' && buf[i - 3] == '\r') {
            return i + 1;
        }
    }
    return 0;
}

static bool equals(const char *s, size_t len, const char *literal)
{
    return strlen(literal) == len && memcmp(s, literal, len) == 0;
}

static bool equals_nocase(const char *s, size_t len, const char *literal)
{
    return strlen(literal) == len && strncasecmp(s, literal, len) == 0;
}

static http_method_t classify_method(const char *name, size_t len)
{
    static const char *const others[] = {
        "POST", "PUT", "DELETE", "CONNECT", "OPTIONS", "TRACE", "PATCH"};
    if (equals(name, len, "GET")) {
        return HTTP_GET;
    }
    if (equals(name, len, "HEAD")) {
        return HTTP_HEAD;
    }
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        if (equals(name, len, others[i])) {
            return HTTP_OTHER_METHOD;
        }
    }
    return HTTP_UNKNOWN_METHOD;
}

/* "GET /path HTTP/1.1": exactly one space between the three parts. */
static parse_status_t parse_request_line(const char *line, size_t len, http_request_t *req)
{
    const char *end = line + len;
    const char *p = line;

    const char *method = p;
    while (p < end && is_tchar((unsigned char)*p)) {
        p++;
    }
    if (p == method || p == end || *p != ' ') {
        return fail(req, 400);
    }
    req->method_name = method;
    req->method_len = (size_t)(p - method);
    req->method = classify_method(method, req->method_len);
    p++;

    const char *target = p;
    while (p < end && *p != ' ') {
        if ((unsigned char)*p <= 0x20 || (unsigned char)*p == 0x7f) {
            return fail(req, 400);
        }
        p++;
    }
    if (p == target || p == end) {
        return fail(req, 400);
    }
    req->target = target;
    req->target_len = (size_t)(p - target);
    if (req->target_len > HTTP_MAX_TARGET) {
        return fail(req, 414);
    }
    p++;

    size_t rest = (size_t)(end - p);
    if (rest != 8 || memcmp(p, "HTTP/", 5) != 0 || p[6] != '.' || p[5] < '0' || p[5] > '9' ||
        p[7] < '0' || p[7] > '9') {
        return fail(req, 400);
    }
    if (p[5] != '1') {
        return fail(req, 505); /* HTTP/2 and later use a different framing */
    }
    req->minor_version = p[7] - '0';
    return PARSE_OK;
}

/* "Name: value": no space before the colon, optional spaces around the value. */
static parse_status_t parse_header_line(const char *line, size_t len, http_request_t *req)
{
    if (len > 0 && (line[0] == ' ' || line[0] == '\t')) {
        return fail(req, 400); /* obsolete line folding is rejected (RFC 9112 5.2) */
    }
    const char *colon = memchr(line, ':', len);
    if (colon == NULL || colon == line) {
        return fail(req, 400);
    }
    for (const char *c = line; c < colon; c++) {
        if (!is_tchar((unsigned char)*c)) {
            return fail(req, 400);
        }
    }
    const char *value = colon + 1;
    const char *end = line + len;
    while (value < end && (*value == ' ' || *value == '\t')) {
        value++;
    }
    while (end > value && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    for (const char *c = value; c < end; c++) {
        if (!is_field_char((unsigned char)*c)) {
            return fail(req, 400);
        }
    }
    if (req->num_headers == HTTP_MAX_HEADERS) {
        return fail(req, 431);
    }
    http_header_t *h = &req->headers[req->num_headers++];
    h->name = line;
    h->name_len = (size_t)(colon - line);
    h->value = value;
    h->value_len = (size_t)(end - value);
    return PARSE_OK;
}

/* Does a comma-separated header value contain the token (case-insensitive)? */
static bool has_token(const http_header_t *h, const char *token)
{
    const char *p = h->value;
    const char *end = h->value + h->value_len;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == ',')) {
            p++;
        }
        const char *start = p;
        while (p < end && *p != ',') {
            p++;
        }
        const char *stop = p;
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t')) {
            stop--;
        }
        if (equals_nocase(start, (size_t)(stop - start), token)) {
            return true;
        }
    }
    return false;
}

/* Header rules that depend on more than one line. */
static parse_status_t check_semantics(http_request_t *req)
{
    size_t hosts = 0;
    bool have_length = false;
    size_t length = 0;

    for (size_t i = 0; i < req->num_headers; i++) {
        const http_header_t *h = &req->headers[i];
        if (equals_nocase(h->name, h->name_len, "Host")) {
            hosts++;
        } else if (equals_nocase(h->name, h->name_len, "Transfer-Encoding")) {
            return fail(req, 501); /* chunked request bodies are not supported */
        } else if (equals_nocase(h->name, h->name_len, "Content-Length")) {
            if (h->value_len == 0) {
                return fail(req, 400);
            }
            size_t value = 0;
            for (size_t k = 0; k < h->value_len; k++) {
                char c = h->value[k];
                if (c < '0' || c > '9') {
                    return fail(req, 400);
                }
                if (value > HTTP_MAX_BODY) {
                    return fail(req, 413);
                }
                value = value * 10 + (size_t)(c - '0');
            }
            /* Two Content-Length headers that disagree make the framing ambiguous. */
            if (have_length && value != length) {
                return fail(req, 400);
            }
            have_length = true;
            length = value;
        }
    }

    if (hosts > 1 || (req->minor_version >= 1 && hosts == 0)) {
        return fail(req, 400); /* HTTP/1.1 requires exactly one Host (RFC 9112 3.2) */
    }
    if (length > HTTP_MAX_BODY) {
        return fail(req, 413);
    }
    req->content_length = length;

    const http_header_t *connection = http_find_header(req, "Connection");
    if (req->minor_version >= 1) {
        req->keep_alive = !(connection && has_token(connection, "close"));
    } else {
        req->keep_alive = connection && has_token(connection, "keep-alive");
    }
    return PARSE_OK;
}

parse_status_t http_parse_request(const char *buf, size_t len, http_request_t *req)
{
    memset(req, 0, sizeof(*req));

    /* A server should ignore empty lines before a request (RFC 9112 2.2). */
    size_t skip = 0;
    while (skip + 1 < len && buf[skip] == '\r' && buf[skip + 1] == '\n') {
        skip += 2;
    }
    const char *start = buf + skip;
    size_t avail = len - skip;

    size_t head = find_head_end(start, avail);
    if (head == 0) {
        /* Give up early on a request line that can never fit. */
        const char *eol = memchr(start, '\n', avail);
        if (eol == NULL && avail > HTTP_MAX_TARGET + 32) {
            return fail(req, 414);
        }
        if (avail >= HTTP_MAX_HEAD_BYTES) {
            return fail(req, 431);
        }
        return PARSE_INCOMPLETE;
    }
    if (head > HTTP_MAX_HEAD_BYTES) {
        return fail(req, 431);
    }
    req->head_length = skip + head;

    /* Split into lines. Every line must end in CRLF; a bare CR or LF is an error. */
    const char *p = start;
    const char *head_end = start + head - 2; /* the final CRLF ends the empty line */
    bool first = true;
    while (p < head_end) {
        const char *cr = memchr(p, '\r', (size_t)(head_end - p));
        if (cr == NULL || cr[1] != '\n') {
            return fail(req, 400);
        }
        size_t line_len = (size_t)(cr - p);
        if (memchr(p, '\n', line_len) != NULL) {
            return fail(req, 400);
        }
        parse_status_t status =
            first ? parse_request_line(p, line_len, req) : parse_header_line(p, line_len, req);
        if (status != PARSE_OK) {
            return status;
        }
        first = false;
        p = cr + 2;
    }
    if (first) {
        return fail(req, 400);
    }
    return check_semantics(req);
}

const http_header_t *http_find_header(const http_request_t *req, const char *name)
{
    for (size_t i = 0; i < req->num_headers; i++) {
        if (equals_nocase(req->headers[i].name, req->headers[i].name_len, name)) {
            return &req->headers[i];
        }
    }
    return NULL;
}
