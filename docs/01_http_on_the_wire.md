# Chapter 01: HTTP on the Wire

HTTP/1.1 is text sent over a TCP connection. A browser that wants `/index.html` writes these bytes to the socket:

```text
GET /index.html HTTP/1.1\r\n
Host: example.com\r\n
Accept: text/html\r\n
\r\n
```

The first line is the **request line**: a method, a **target**, and the protocol version, separated by single spaces. Then come **header fields**, one per line, each a name, a colon, and a value. An empty line ends the request head. Every line ends with the two bytes `\r\n` (carriage return, line feed).

The server answers with the same shape:

```text
HTTP/1.1 200 OK\r\n
Date: Tue, 02 Jan 2024 03:04:05 GMT\r\n
Content-Type: text/html; charset=utf-8\r\n
Content-Length: 14\r\n
Connection: keep-alive\r\n
\r\n
<h1>home</h1>\n
```

A **status line** (version, status code, reason phrase), headers, an empty line, and then the **body**: exactly `Content-Length` bytes. The length is what lets the client know where this response ends and the next one begins, because the connection stays open for more requests.

## What this guide builds

`http_server` serves the files under one directory:

```bash
make build
./http_server -p 8080 -r ./public -t 10
curl -i http://localhost:8080/
```

It answers `GET` and `HEAD`, keeps connections open between requests, accepts several requests sent at once (pipelining), streams files with `sendfile`, refuses any path that would leave the directory, and closes idle or stalled connections. It does not implement TLS, compression, range requests, or request bodies; chapter 6 explains what it does with a body it is sent anyway.

## How the code is laid out

The parts that deal with bytes and strings have no sockets in them, so they can be tested on their own. The event loop is the only code that touches the network.

```text
+------------------+      +-------------------+      +--------------------+
| server.c         | ---> | http_parser.c     |      | http_response.c    |
| epoll loop,      |      | bytes to a        |      | status line,       |
| connections      |      | request struct    |      | headers, MIME      |
+------------------+      +-------------------+      +--------------------+
         |
         v
+------------------+      +-------------------+
| http_path.c      |      | socket_ops.c      |
| target to file,  |      | listen socket,    |
| root containment |      | non-blocking      |
+------------------+      +-------------------+
```

| File | Responsibility | Chapter |
| :--- | :--- | :--- |
| `src/http_parser.c` | Parse a request head from a byte buffer | 2 |
| `src/http_path.c` | Map a target to a file inside the root | 3 |
| `src/http_response.c` | Format the status line and headers | 4 |
| `src/server.c` | Accept, read, answer, and close connections | 5 to 7 |
| `src/socket_ops.c` | Create the listening socket (from tcp-server-c) | 1 |
| `src/main.c` | Command-line options, signals, start the server | 1 |

## Where it comes from

The event loop is the one from `tcp-server-c`: one thread, non-blocking sockets, and `epoll` in edge-triggered mode. An echo server can copy bytes as they arrive, but HTTP cannot: it must wait until a whole request head has arrived, decide what to send, and then send a response that may be megabytes long while more requests wait behind it. Each connection therefore carries more state:

```c
typedef struct connection {
    int fd;
    char in[IN_BUF_SIZE];  /* bytes received but not yet used */
    size_t in_len;
    char out[OUT_BUF_SIZE]; /* the response head being sent */
    size_t out_len;
    size_t out_pos;
    int file_fd;           /* body file, or -1 */
    off_t file_offset;     /* next byte of the file to send */
    off_t file_remaining;  /* bytes of the file still to send */
    ...
} connection_t;
```

`main.c` reads the options, resolves the document root with `realpath()` once (chapter 3 relies on that), ignores `SIGPIPE` so that writing to a client that has gone away returns an error instead of killing the process, and calls `server_run()`. `SIGINT` and `SIGTERM` set a flag that ends the loop, and every connection is closed before the process exits.

The next chapter starts where every request starts: a buffer of bytes that may or may not contain a whole request yet.
