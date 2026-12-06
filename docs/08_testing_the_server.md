# Chapter 08: Testing the Server

The server is split so that most of it can be tested without a network: the parser, the path code, and the response code take bytes or strings and return results. Only `server.c` needs a running server, and it gets an end-to-end test.

```bash
make test                  # unit tests: tests/test_*.c
make test-one T=http_path  # one of them
make integration-test      # the real server, over sockets
make sanitize              # both, under AddressSanitizer and UBSan
make valgrind              # both, under valgrind
```

## Unit tests

Each `tests/test_*.c` file is a standalone program. They use `CHECK` from `tests/check.h` instead of `assert`: `assert` disappears when `NDEBUG` is defined, and with it any call inside it, so `assert(mkdir(path, 0755) == 0)` would silently stop creating the directory.

**`test_http_parser.c`** covers the cases chapter 2 described, and one that is easy to get wrong: it feeds the parser every prefix of a request, from one byte to the whole thing, and requires `PARSE_INCOMPLETE` for all but the last. That is what the parser sees when a client's bytes arrive in pieces.

```c
for (size_t i = 0; i < len; i++) {
    CHECK(http_parse_request(text, i, &req) == PARSE_INCOMPLETE);
}
CHECK(http_parse_request(text, len, &req) == PARSE_OK);
```

It also checks every error status: two `Host` headers, a space before a colon, a bare line feed, a folded header line, `HTTP/2.0`, a 2 KiB target, 8 KiB of headers, 65 header fields, and conflicting `Content-Length` values.

**`test_http_path.c`** checks the path rules from chapter 3 as data (`/docs/sub/../a.txt` must become `docs/a.txt`, `/%2e%2e/etc/passwd` must be 403) and then builds a real directory tree in `/tmp`, including a symbolic link that points outside it, to check `http_open_file`.

**`test_http_response.c`** checks the exact head for a fixed time, so the `Date` format is tested to the character.

## The integration test

`tests/integration.sh` builds a document root (a page, a directory with an index, a 5 MiB random file, a name with a space, and a symbolic link out of the root), starts `http_server` on a free port with a 2-second timeout, runs `tests/integration.py`, and finally stops the server with `SIGINT`, requiring a clean exit.

`integration.py` talks HTTP over raw sockets rather than through an HTTP library. A library would fix up exactly the requests the test needs to send badly. With raw sockets the test can:

- send three requests in one `send()` and check the three responses come back in order;
- send a request one byte at a time;
- send a request with a body, followed by another request, and check the body was skipped;
- send a malformed header and check the server answers 400 and then closes;
- send half a request and check for `408` after the timeout;
- download the 5 MiB file 20 times in parallel and compare every copy's SHA-256 with the original.

The slow-reader check deserves a note, because its first version was wrong. It shrank the client's receive buffer to 4 KiB to slow it down. On the loopback interface that is far below the segment size, so TCP's protection against tiny windows made the sender wait on its persist timer, the transfer stalled for more than two seconds, and the server's idle timeout correctly closed the connection. The test now pauses, then reads in small pieces, which still makes `sendfile` stop at `EAGAIN` and resume on `EPOLLOUT`.

## Sanitizers and valgrind

`make sanitize` rebuilds everything with AddressSanitizer and UndefinedBehaviorSanitizer and runs both the unit tests and the integration test, so every buffer access in a real HTTP exchange is checked. `make valgrind` runs the server itself under valgrind during the integration test. Both run in CI on every pull request, together with gcc and clang builds, cppcheck, clang-format, and a build inside the repository's Docker image.
