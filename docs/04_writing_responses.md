# Chapter 04: Writing Responses

A response head is a few lines of text, so `src/http_response.c` is short. What matters is that every response tells the client exactly how long its body is, because the connection stays open and the next response follows immediately.

## The head

```c
int http_format_head(char *buf,
                     size_t size,
                     int status,
                     const char *content_type,
                     unsigned long long content_length,
                     bool keep_alive,
                     const char *extra_headers,
                     time_t now);
```

It writes, for example:

```text
HTTP/1.1 200 OK
Date: Tue, 02 Jan 2024 03:04:05 GMT
Server: http-server-c
Content-Type: text/html; charset=utf-8
Content-Length: 14
Connection: keep-alive
```

followed by the empty line. Every response uses `HTTP/1.1`, even to an HTTP/1.0 client: the version in a response says what the server supports, and HTTP/1.0 clients ignore what they do not understand.

**`Date`** is required from servers that have a clock (RFC 9110 6.6.1). The format is fixed, always in GMT, and does not depend on the locale: `gmtime_r` plus `strftime` with `"%a, %d %b %Y %H:%M:%S GMT"`. The time is passed in as a parameter instead of read inside the function, so the unit test can check the exact output for a known instant.

**`Content-Length`** comes from `fstat` on the open file (chapter 3). It is always present, even for errors, so the client can find the end of every response without the server closing the connection.

**`Connection`** is always stated, `keep-alive` or `close`. HTTP/1.1 clients would assume keep-alive anyway, but saying it makes the server's decision visible in a packet capture and to HTTP/1.0 clients.

If the head does not fit in the buffer, the function returns -1 instead of a truncated head. A truncated head would be worse than none: the client would read the start of the body as headers.

## MIME types

The browser decides how to show a body from `Content-Type`, not from the file name. `http_mime_type` looks at the extension, case-insensitively:

```text
index.html   ->  text/html; charset=utf-8
photo.JPG    ->  image/jpeg
app.wasm     ->  application/wasm
README       ->  application/octet-stream
/dir.d/file  ->  application/octet-stream   (the dot is in a directory name)
```

Unknown types are sent as `application/octet-stream`, which browsers download instead of trying to display. Text types carry `charset=utf-8`; without it a browser may guess the encoding and show the wrong characters.

## HEAD

`HEAD` asks for the headers a `GET` would get, without the body. The server builds the same head, including the real `Content-Length` of the file, and then simply does not send the file. Clients use this to check a file's size or existence cheaply. Note that the `Content-Length` of a `HEAD` response describes the body that *would* be sent; the client must not wait for it.

## Errors

Every error gets a small `text/plain` body, such as `404 Not Found\n`, so a person looking at the response with `curl` sees what happened. Some errors need an extra header:

| Status | Extra header | Why |
| :--- | :--- | :--- |
| 301 | `Location: /docs/` | Where to go instead |
| 405 | `Allow: GET, HEAD` | Required by RFC 9110 15.5.6 |

The `Location` header copies the request target, which came from the client. That is safe here only because the parser already rejected control characters in the target (chapter 2): a target containing `\r\n` could otherwise add arbitrary headers to the response (**response splitting**).

Whether the connection stays open after an error depends on the error. A `404` for a well-formed request is just an answer, and the connection is kept if the client asked. A `400` for a malformed request is different: the server no longer knows where the next request would begin, so it closes the connection after answering (chapter 7).

## Logging

The server prints one line per request to standard output:

```text
GET /index.html 200
GET /missing 404
- - 400
```

`main.c` sets standard output to line buffering, so each line is written as soon as it is complete even when the output is a file or a pipe. Requests that could not be parsed have no trustworthy method or target, so they are logged as `- -`.
