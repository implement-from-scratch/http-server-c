# Chapter 02: Parsing Requests

TCP delivers a stream of bytes, not messages. One `read()` may return half a request line, or three whole requests, or the end of one request and the start of the next. The parser in `src/http_parser.c` is written for that: it looks at whatever bytes the connection has collected and answers one of three things.

```c
typedef enum {
    PARSE_INCOMPLETE, /* need more bytes */
    PARSE_OK,         /* a whole request head was parsed */
    PARSE_ERROR       /* malformed or over a limit; see error_status */
} parse_status_t;
...
parse_status_t http_parse_request(const char *buf, size_t len, http_request_t *req);
```

It never reads past `len`, never modifies the buffer, and keeps no state between calls. That makes it easy to test (chapter 8 feeds it every prefix of a request, one byte longer each time) and means the server can simply call it again after each read.

## Finding the end of the head

A request head ends at the first empty line, the four bytes `\r\n\r\n`. Until they have arrived, the answer is `PARSE_INCOMPLETE`:

```c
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
```

"Incomplete" cannot be allowed to last forever. A client that sends header after header without ever finishing would make the server buffer without limit, so the head is capped at `HTTP_MAX_HEAD_BYTES` (8 KiB) and answered with `431 Request Header Fields Too Large`. A request line with no end in sight is answered with `414 URI Too Long` as soon as it passes the target limit, without waiting for the rest.

The parser also skips empty lines before a request. RFC 9112 asks servers to do this because some clients send an extra `\r\n` after a request body.

## The request line

```text
GET /docs/index.html HTTP/1.1
```

`parse_request_line` checks the three parts strictly:

- The method is a **token**: letters, digits, and a few symbols, nothing else.
- Exactly one space separates the parts. `GET  /` (two spaces) or a trailing space is a `400 Bad Request`.
- The target is everything up to the next space, with no control characters, at most 2048 bytes.
- The version is exactly `HTTP/1.x`. `HTTP/2.0` gets `505 HTTP Version Not Supported`, anything else `400`.

The method is classified for later: `GET` and `HEAD` are served, the other standard methods get `405 Method Not Allowed`, and words that are not HTTP methods at all get `501 Not Implemented`.

## Header fields

Each following line is `Name: value`. The name must be a token with no space before the colon; the value is trimmed of spaces and tabs at both ends and may contain any visible character. The parser stores pointers into the buffer rather than copies:

```c
typedef struct {
    const char *name;
    size_t name_len;
    const char *value;
    size_t value_len;
} http_header_t;
```

Lines must end in `\r\n`. A bare `\n` or `\r` inside the head is an error, and so is a line that starts with a space (an old way of continuing a header on the next line, which RFC 9112 now forbids).

## Why so strict?

It is tempting to accept anything a browser might plausibly send. But when two programs read the same bytes differently, an attacker can use the difference. **Request smuggling** works this way: a proxy in front of the server decides a request ends at one place, the server decides it ends somewhere else, and the leftover bytes become a request the proxy never checked. The defence is to reject ambiguity rather than guess. The checks after the headers are about exactly that:

```c
static parse_status_t check_semantics(http_request_t *req)
```

- HTTP/1.1 requires exactly one `Host` header. Zero or two is a `400`.
- `Content-Length` must be digits only. Two `Content-Length` headers that disagree are a `400`, because the server cannot know which one the sender meant.
- `Transfer-Encoding` (chunked bodies) is answered with `501`. This server does not decode chunked bodies, and guessing where such a body ends would be exactly the ambiguity above.
- Bodies over 1 MiB are `413 Content Too Large`.

## Keep-alive

The parser also decides whether the client wants the connection kept open, because the rule depends on the version:

- HTTP/1.1: keep it open unless `Connection` contains `close`.
- HTTP/1.0: close it unless `Connection` contains `keep-alive`.

`Connection` is a comma-separated list, so `Connection: Upgrade, close` counts as close. `has_token` splits the value and compares each item without regard to case.

## What the server does with the result

`PARSE_OK` gives the server a filled-in `http_request_t`, including `head_length`, the number of bytes the head used. Chapter 6 shows how the server removes exactly those bytes and parses again, which is how pipelined requests are handled. `PARSE_ERROR` gives an `error_status` to send back; after a malformed request the server cannot know where the next one would start, so it answers and closes the connection (chapter 7).
