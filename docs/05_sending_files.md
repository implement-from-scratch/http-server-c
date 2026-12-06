# Chapter 05: Sending Files with sendfile

The obvious way to send a file is a loop that reads a chunk into a buffer and writes the buffer to the socket. It works, but every byte crosses from the kernel into the process and back again:

```text
+-----------+  read()   +-----------------+  write()  +--------------+
| page      | --------> | buffer in the   | --------> | socket send  |
| cache     |           | server process  |           | buffer       |
+-----------+           +-----------------+           +--------------+
```

`sendfile()` asks the kernel to do the copy itself, from the file's pages straight to the socket:

```text
+-----------+              sendfile()              +--------------+
| page      | -----------------------------------> | socket send  |
| cache     |                                      | buffer       |
+-----------+                                      +--------------+
```

There is no user-space buffer to size, no extra copy, and one system call per chunk instead of two. The connection only needs to remember which file and how far it has got:

```c
int file_fd;           /* body file, or -1 */
off_t file_offset;     /* next byte of the file to send */
off_t file_remaining;  /* bytes of the file still to send */
```

## Partial sends

The socket is non-blocking. When its send buffer is full, `sendfile` sends what fits and returns that count, or returns -1 with `EAGAIN` if nothing fit. Either way the server must stop, wait until the socket is writable, and continue from the right byte. `sendfile` makes the last part easy: given a pointer to the offset, it advances it by the number of bytes it sent.

```c
while (c->file_remaining > 0) {
    size_t chunk =
        c->file_remaining < SENDFILE_CHUNK ? (size_t)c->file_remaining : SENDFILE_CHUNK;
    /* sendfile advances file_offset itself, so a partial send resumes
     * at the right byte next time. */
    ssize_t n = sendfile(c->fd, c->file_fd, &c->file_offset, chunk);
    if (n > 0) {
        c->file_remaining -= n;
        c->last_active = time(NULL);
    } else if (n == 0) {
        return -1; /* the file got shorter after we sent its length */
    } else if (errno == EINTR) {
        continue;
    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return 0;
    } else {
        return -1;
    }
}
```

This is the second half of `conn_flush` in `src/server.c`. The first half writes the response head from `c->out` the same way, with `write()` and `out_pos`. The function returns 1 when everything is out, 0 when the socket is full, and -1 when the connection has failed.

The `n == 0` case looks impossible but is not. `sendfile` returns 0 at the end of the file. If someone truncates the file after the server sent its `Content-Length`, the server cannot send the bytes it promised, and the only honest thing left is to close the connection so the client sees an incomplete response rather than a short one it might trust.

Chunks are capped at 1 MiB so that one large download cannot keep the event loop busy for long while other connections wait.

## Waiting for EPOLLOUT

When `conn_flush` returns 0, the connection asks `epoll` to report when the socket is writable again:

```c
ev.events = EPOLLIN | EPOLLET | (c->responding ? EPOLLOUT : 0);
```

`EPOLLOUT` is only requested while a response is in progress. A socket is writable almost all the time, so asking for `EPOLLOUT` permanently would wake the loop for nothing.

With edge-triggered `epoll`, re-arming with `EPOLL_CTL_MOD` also reports a condition that is already true. That matters here: if the socket drained between `EAGAIN` and the `epoll_ctl` call, the server still gets the event and does not stall forever.

## Linux only

`sendfile` in this form is Linux's. FreeBSD and macOS have a `sendfile` with a different signature, and `epoll` is Linux-only too, so this server builds on Linux. The guide's `Dockerfile` and CI both use Ubuntu.
