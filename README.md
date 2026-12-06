# HTTP/1.1 Server in C

A static file server built from scratch on Linux `epoll`: it parses HTTP/1.1 requests, maps URLs to files without letting them escape the document root, and streams files with `sendfile`. It continues where [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c) stops. It is an educational implementation, not meant for production use.

## Architecture Overview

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

- **`src/http_parser.c`**: parses one request head from a byte buffer. Pure function, no sockets: returns incomplete, a request, or an error status. Enforces limits (414, 431, 413) and strict framing.
- **`src/http_path.c`**: turns a target into a path (percent-decoding, removing `.` and `..`, refusing to climb above the root), then opens it only if `realpath()` shows it is inside the root, so symbolic links cannot escape.
- **`src/http_response.c`**: status line, `Date`, `Content-Type`, `Content-Length`, `Connection`.
- **`src/server.c`**: one thread, non-blocking sockets, edge-triggered `epoll`; keep-alive, pipelining, `sendfile`, timeouts, lingering close.
- **`src/main.c`**: options, signals, document root.

## Memory Layout

Each connection owns fixed buffers, so the server's memory use per connection is constant no matter what a client sends:

```text
conns[MAX_FDS]  (one pointer per file descriptor)
+------+
| [5]  | ---> connection_t (heap, about 18 KiB)
| [6]  |      +-------------------------------------------------+
| ...  |      | fd                                              |
+------+      | in[12 KiB]   [ request | next request | free ]  |
              |               in_len --------------------^      |
              | out[6 KiB]   [ sent | response head to send ]   |
              |               out_pos ---^     out_len ----^    |
              | file_fd, file_offset, file_remaining            |
              | discard          (request body bytes to skip)   |
              | keep_alive, closing, peer_closed                |
              | last_active, request_started  (timeouts)        |
              | prev, next       (list of all connections)      |
              +-------------------------------------------------+
```

The input buffer holds a complete request head (at most 8 KiB) plus the start of the next pipelined request. The output buffer holds only the response head; file bodies go from the page cache to the socket with `sendfile` and never pass through it.

## How it Works

1. **Accept**: new connections are made non-blocking and registered with `epoll` (edge-triggered).
2. **Read**: on `EPOLLIN`, read until `EAGAIN` into the connection's input buffer.
3. **Parse**: `http_parse_request` reports incomplete (wait), an error (answer and close), or a request.
4. **Resolve**: the target becomes a clean path; `realpath()` and a prefix check keep it inside the root; directories serve `index.html` or redirect to add a trailing slash.
5. **Respond**: the head is written from the output buffer, then the file with `sendfile`, resuming on `EPOLLOUT` after partial sends.
6. **Next**: the used bytes are removed and the loop parses again (pipelining), or the connection closes with a lingering close.
7. **Timeouts**: once a second, idle connections are closed and unfinished requests get 408.

## Building and Testing

Linux only (`epoll`, Linux `sendfile`). Requires a C11 compiler, `make`, and Python 3 for the integration test.

```bash
make build                     # ./http_server
./http_server -p 8080 -r ./public -t 10
make test                      # unit tests (parser, paths, responses)
make test-one T=http_parser    # one unit test
make integration-test          # the real server over raw sockets
make check                     # format-check, cppcheck, unit and integration tests
make sanitize                  # everything under ASan and UBSan
make valgrind                  # everything, with the server under valgrind
make docker-check              # check and sanitize inside the Dockerfile's image
```

Formatting uses clang-format 18.1.8 (`pipx install clang-format==18.1.8`), the version CI pins.

## Documentation

The guide in [docs/](docs/README.md) explains the code chapter by chapter:

1. [HTTP on the Wire](docs/01_http_on_the_wire.md)
2. [Parsing Requests](docs/02_parsing_requests.md)
3. [From URL to File](docs/03_from_url_to_file.md)
4. [Writing Responses](docs/04_writing_responses.md)
5. [Sending Files with sendfile](docs/05_sending_files.md)
6. [Keep-Alive and Pipelining](docs/06_keep_alive_and_pipelining.md)
7. [Timeouts and Closing](docs/07_timeouts_and_closing.md)
8. [Testing the Server](docs/08_testing_the_server.md)

## Limitations

`GET` and `HEAD` of static files only. No TLS, compression, range requests, chunked request bodies, or virtual hosts. Chapter 3 describes the remaining race between `realpath()` and `open()`.

## License

MIT. See [LICENSE](LICENSE).
