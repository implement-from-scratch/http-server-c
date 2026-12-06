# Chapter 06: Keep-Alive and Pipelining

Opening a TCP connection costs a round trip before the first byte of the request, and a page needs many files. HTTP/1.1 therefore keeps connections open by default: after a response, the client may send the next request on the same connection. It may even send several requests without waiting for the answers. That is **pipelining**, and a server must handle it whether or not it expects it.

## One loop for every connection

All of this lives in `conn_handle` in `src/server.c`. It moves a connection forward as far as it can go without blocking, and every event for that connection simply calls it again.

```text
+---------------------+       +-----------------------+
| finish the response |  ---> | read what has arrived |
| being sent          |       | (until EAGAIN)        |
+---------------------+       +-----------------------+
           ^                              |
           |                              v
+---------------------+       +-----------------------+
| queue the response, |  <--- | skip any request body |
| drop the used bytes |       | then parse a head     |
+---------------------+       +-----------------------+
```

In code, the order is:

1. If a response is in progress, flush it. If the socket is full, stop and wait for `EPOLLOUT`.
2. Read whatever the socket has, until `EAGAIN`, a full buffer, or EOF.
3. Drop bytes that belong to a request body (below).
4. Parse the buffer. Incomplete: stop and wait for more. A request: queue the response, remove `head_length` bytes, and go round again.

Step 1 comes first on purpose. Requests are answered in order, one at a time; the next request is not even parsed until the previous response is completely out. That keeps a connection's memory use fixed: one input buffer, one head, one file.

## Leftover bytes

After a request is handled, the buffer may already hold the start, or all, of the next one:

```c
queue_response(s, c, &req);
conn_consume(c, req.head_length);
c->discard = req.content_length;
```

`conn_consume` moves the remaining bytes to the front of the buffer. The loop then flushes the response and parses again, which answers a pipelined request even though no new data arrived. The integration test sends three requests in a single `send()` and checks that three responses come back in order.

This is also why the parser must report exactly how many bytes it used. If it consumed one byte too many or too few, every later request on the connection would be misread.

## Request bodies

`GET` and `HEAD` requests normally have no body, but a client may send one, and `POST` requests (answered with 405) usually do. The server does not need the body, but it cannot ignore it either: those bytes are on the connection, in front of the next request. So it reads and drops exactly `Content-Length` bytes before parsing again:

```c
if (c->discard > 0) {
    size_t n = c->discard < c->in_len ? c->discard : c->in_len;
    conn_consume(c, n);
    c->discard -= n;
    ...
}
```

Chapter 2 explained why `Transfer-Encoding: chunked` is refused with 501: without decoding the chunks, the server could not know how many bytes to drop.

## When the connection ends

A response is followed by another request only if both sides agree to keep the connection: the client said so (chapter 2's rules), and the response was not a parse error. Otherwise, after the last byte is sent, the server closes, carefully, as chapter 7 explains.

If the client closes its side (`read()` returns 0) while the server still has a buffered, complete request, that request is still answered before the connection is closed. A client may legitimately send its last request and shut down its writing side in one go.

## Edge-triggered reads, again

The event loop uses edge-triggered `epoll`, inherited from tcp-server-c: an event is reported once per change, not once per call. Every path through `conn_handle` therefore either reads until `EAGAIN` or re-arms the descriptor with `EPOLL_CTL_MOD`, which reports any data that is already waiting. A new connection gets one call to `conn_handle` straight after `accept()`, because its first request may have arrived together with the connection and would never be reported again.
