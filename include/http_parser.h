#ifndef HTTP_PARSER_H
#define HTTP_PARSER_H

#include <stdbool.h>
#include <stddef.h>

/* Limits. A request that exceeds one is answered with an error status. */
#define HTTP_MAX_HEAD_BYTES 8192 /* request line + headers: 431 */
#define HTTP_MAX_TARGET 2048     /* request target length: 414 */
#define HTTP_MAX_HEADERS 64      /* number of header fields: 431 */
#define HTTP_MAX_BODY 1048576    /* Content-Length we will read and discard: 413 */

typedef enum {
    HTTP_GET,
    HTTP_HEAD,
    HTTP_OTHER_METHOD,  /* a standard method this server does not allow: 405 */
    HTTP_UNKNOWN_METHOD /* not a method we recognise: 501 */
} http_method_t;

typedef enum {
    PARSE_INCOMPLETE, /* need more bytes */
    PARSE_OK,         /* a whole request head was parsed */
    PARSE_ERROR       /* malformed or over a limit; see error_status */
} parse_status_t;

/* A header field. Points into the caller's buffer; not NUL-terminated. */
typedef struct {
    const char *name;
    size_t name_len;
    const char *value;
    size_t value_len;
} http_header_t;

/*
 * A parsed request head. Every pointer refers to the buffer passed to
 * http_parse_request, which must stay unchanged while the request is used.
 */
typedef struct {
    http_method_t method;
    const char *method_name;
    size_t method_len;
    const char *target;
    size_t target_len;
    int minor_version; /* 0 for HTTP/1.0, 1 for HTTP/1.1 */
    http_header_t headers[HTTP_MAX_HEADERS];
    size_t num_headers;
    size_t head_length;    /* bytes consumed, including the blank line */
    size_t content_length; /* body bytes that follow the head */
    bool keep_alive;       /* whether the client wants the connection kept */
    int error_status;      /* HTTP status to answer with when PARSE_ERROR */
} http_request_t;

/*
 * Parses one request head from the start of buf. Returns PARSE_INCOMPLETE
 * until the blank line that ends the head has arrived. Never reads past len
 * and never modifies buf.
 */
parse_status_t http_parse_request(const char *buf, size_t len, http_request_t *req);

/* Case-insensitive header lookup. Returns NULL if the header is absent. */
const http_header_t *http_find_header(const http_request_t *req, const char *name);

#endif /* HTTP_PARSER_H */
