# Chapter 07: Timeouts and Closing

A server that waits forever for a client can be taken down by clients that do nothing. And a server that closes a connection carelessly can destroy the response it has just sent. This chapter covers both.

## Two kinds of waiting

Every connection records two times:

```c
time_t last_active;     /* last time any byte moved */
time_t request_started; /* when the current partial request began, or 0 */
```

`epoll_wait` is called with a one-second timeout, so the loop wakes at least once a second and runs `sweep_timeouts`:

```c
if (!c->responding && !c->closing && c->request_started != 0 &&
    now - c->request_started >= limit) {
    printf("- - 408\n");
    queue_error(c, 408, false, true, NULL);
    c->in_len = 0;
    conn_handle(s, c);
} else if (now - c->last_active >= limit) {
    conn_close(s, c);
}
```

**An idle connection**, with no request in progress, is closed silently once nothing has moved for the timeout (`-t`, 10 seconds by default). Keep-alive is a courtesy; the client will reconnect if it needs to.

**A slow request** gets `408 Request Timeout`. Measuring from `request_started` rather than `last_active` matters. A client that sends one byte of its request every few seconds always looks active, and could hold a connection, and its buffer, forever. This is the **slowloris** attack: thousands of such connections exhaust a server without much traffic. Giving the whole request head a deadline defeats it.

The same `last_active` rule also ends downloads that stop making progress, for example a client that stops reading in the middle of a large file.

## Closing without losing the response

When the server decides to close a connection, after a bad request or when the client asked for `Connection: close`, the obvious code is to send the response and call `close()`. That can make the client receive nothing at all.

If a socket still has unread incoming data when it is closed, the kernel does not send a polite FIN. It sends a **reset** (RST). A client that receives a reset may discard the data it had received but not yet read, including the response. This happens exactly in the cases where closing is most likely: a client that sent a malformed request may well have sent more bytes after it.

The fix is a **lingering close**:

```c
if (!c->keep_alive) {
    /* Lingering close: stop sending, but keep reading until the
     * client closes. Closing with unread input would make the
     * kernel send a reset, which can destroy the response we
     * just sent before the client has read it. */
    shutdown(c->fd, SHUT_WR);
    c->closing = true;
}
```

`shutdown(SHUT_WR)` sends the FIN, so the client sees the end of the response, but the socket stays open for reading. While `closing` is set, the server reads and drops whatever arrives, until the client closes its side or the timeout passes. Only then does it call `close()`, with nothing left unread.

## Graceful shutdown

`SIGINT` and `SIGTERM` set a flag:

```c
static volatile sig_atomic_t g_running = 1;
```

The handler does nothing else, because almost no library function is safe to call from a signal handler. The next `epoll_wait` returns (with `EINTR`, or within a second at most), the loop sees the flag, closes every connection, and `server_run` returns 0. The integration test checks this: it stops the server with `SIGINT` and requires a clean exit and the `Shutting down` log line.

`SIGPIPE` is ignored (chapter 1). Without that, writing to a connection the client has already closed would kill the whole server instead of returning `EPIPE` for that one connection.
