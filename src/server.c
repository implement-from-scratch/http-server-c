#include "server.h"

#include "http_parser.h"
#include "http_path.h"
#include "http_response.h"
#include "socket_ops.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS 128
#define MAX_FDS 4096
/* Room for a full request head plus the start of the next pipelined one. */
#define IN_BUF_SIZE (HTTP_MAX_HEAD_BYTES + 4096)
/* Status line and headers (a Location header can carry a 2 KiB target). */
#define OUT_BUF_SIZE 6144
#define SENDFILE_CHUNK (1 << 20)

typedef struct connection {
    int fd;
    char in[IN_BUF_SIZE];
    size_t in_len;
    char out[OUT_BUF_SIZE];
    size_t out_len;
    size_t out_pos;
    int file_fd;            /* body file, or -1 */
    off_t file_offset;      /* next byte of the file to send */
    off_t file_remaining;   /* bytes of the file still to send */
    size_t discard;         /* request body bytes still to be read and dropped */
    bool responding;        /* a response is queued or being written */
    bool keep_alive;        /* keep the connection after this response */
    bool closing;           /* response sent, write side shut, draining input */
    bool peer_closed;       /* the client sent EOF */
    time_t last_active;     /* last time any byte moved */
    time_t request_started; /* when the current partial request began, or 0 */
    struct connection *prev;
    struct connection *next;
} connection_t;

typedef struct {
    const server_config_t *config;
    int epoll_fd;
    connection_t *conns[MAX_FDS];
    connection_t *list; /* every open connection, for the timeout sweep */
} server_t;

static volatile sig_atomic_t g_running = 1;

void server_stop_signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

/* -------------------------------------------------------------------------
 * Connection lifetime
 * ---------------------------------------------------------------------- */

static connection_t *conn_new(server_t *s, int fd)
{
    connection_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    c->fd = fd;
    c->file_fd = -1;
    c->last_active = time(NULL);
    c->next = s->list;
    if (s->list) {
        s->list->prev = c;
    }
    s->list = c;
    s->conns[fd] = c;
    return c;
}

static void conn_close(server_t *s, connection_t *c)
{
    epoll_ctl(s->epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
    close(c->fd);
    if (c->file_fd >= 0) {
        close(c->file_fd);
    }
    if (c->prev) {
        c->prev->next = c->next;
    } else {
        s->list = c->next;
    }
    if (c->next) {
        c->next->prev = c->prev;
    }
    s->conns[c->fd] = NULL;
    free(c);
}

/* Edge-triggered: re-arming with EPOLL_CTL_MOD also reports data that is
 * already waiting, so nothing is missed after we stopped reading for a while. */
static int conn_watch(server_t *s, connection_t *c)
{
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET | (c->responding ? EPOLLOUT : 0);
    ev.data.fd = c->fd;
    return epoll_ctl(s->epoll_fd, EPOLL_CTL_MOD, c->fd, &ev);
}

/* -------------------------------------------------------------------------
 * Reading and writing
 * ---------------------------------------------------------------------- */

/* Reads until the socket would block, the buffer is full, or EOF.
 * Returns the number of bytes read, or -1 on a socket error. */
static ssize_t conn_read(connection_t *c)
{
    ssize_t total = 0;
    while (c->in_len < sizeof(c->in)) {
        ssize_t n = read(c->fd, c->in + c->in_len, sizeof(c->in) - c->in_len);
        if (n > 0) {
            c->in_len += (size_t)n;
            total += n;
            c->last_active = time(NULL);
        } else if (n == 0) {
            c->peer_closed = true;
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            return -1;
        }
    }
    return total;
}

static void conn_consume(connection_t *c, size_t n)
{
    memmove(c->in, c->in + n, c->in_len - n);
    c->in_len -= n;
}

/* Sends the queued head, then the file body with sendfile().
 * Returns 1 when the whole response is out, 0 if the socket is full, -1 on error. */
static int conn_flush(connection_t *c)
{
    while (c->out_pos < c->out_len) {
        ssize_t n = write(c->fd, c->out + c->out_pos, c->out_len - c->out_pos);
        if (n > 0) {
            c->out_pos += (size_t)n;
            c->last_active = time(NULL);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        } else {
            return -1;
        }
    }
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
    if (c->file_fd >= 0) {
        close(c->file_fd);
        c->file_fd = -1;
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Building responses
 * ---------------------------------------------------------------------- */

static void log_request(const http_request_t *req, int status)
{
    printf("%.*s %.*s %d\n",
           (int)req->method_len,
           req->method_name,
           (int)req->target_len,
           req->target,
           status);
}

/* Queues a short text/plain response for a status code. */
static void
queue_error(connection_t *c, int status, bool keep_alive, bool with_body, const char *extra)
{
    char body[96];
    int body_len = snprintf(body, sizeof(body), "%d %s\n", status, http_reason_phrase(status));
    int n = http_format_head(c->out,
                             sizeof(c->out),
                             status,
                             "text/plain; charset=utf-8",
                             (unsigned long long)body_len,
                             keep_alive,
                             extra,
                             time(NULL));
    if (n < 0) {
        n = 0;
    }
    c->out_len = (size_t)n;
    if (with_body && c->out_len + (size_t)body_len <= sizeof(c->out)) {
        memcpy(c->out + c->out_len, body, (size_t)body_len);
        c->out_len += (size_t)body_len;
    }
    c->out_pos = 0;
    c->keep_alive = keep_alive;
    c->responding = true;
}

static void queue_response(server_t *s, connection_t *c, const http_request_t *req)
{
    bool head_only = req->method == HTTP_HEAD;

    if (req->method == HTTP_UNKNOWN_METHOD) {
        queue_error(c, 501, req->keep_alive, true, NULL);
        log_request(req, 501);
        return;
    }
    if (req->method == HTTP_OTHER_METHOD) {
        queue_error(c, 405, req->keep_alive, true, "Allow: GET, HEAD\r\n");
        log_request(req, 405);
        return;
    }

    char rel[HTTP_PATH_MAX];
    bool trailing_slash = false;
    int status =
        http_target_to_path(req->target, req->target_len, rel, sizeof(rel), &trailing_slash);
    http_file_t file;
    if (status == 0) {
        status = http_open_file(s->config->root, rel, trailing_slash, &file);
    }

    if (status == 301) {
        /* Redirect "/docs" to "/docs/", keeping any query string. */
        /* The target is not NUL-terminated (it points into the input
         * buffer), so search it with an explicit bound. */
        size_t path_len = 0;
        while (path_len < req->target_len && req->target[path_len] != '?') {
            path_len++;
        }
        char location[HTTP_MAX_TARGET + 64];
        snprintf(location,
                 sizeof(location),
                 "Location: %.*s/%.*s\r\n",
                 (int)path_len,
                 req->target,
                 (int)(req->target_len - path_len),
                 req->target + path_len);
        queue_error(c, 301, req->keep_alive, !head_only, location);
    } else if (status != 200) {
        queue_error(c, status, req->keep_alive, !head_only, NULL);
    } else {
        int n = http_format_head(c->out,
                                 sizeof(c->out),
                                 200,
                                 http_mime_type(file.path),
                                 (unsigned long long)file.size,
                                 req->keep_alive,
                                 NULL,
                                 time(NULL));
        if (n < 0) {
            close(file.fd);
            queue_error(c, 500, false, !head_only, NULL);
            status = 500;
        } else {
            c->out_len = (size_t)n;
            c->out_pos = 0;
            c->keep_alive = req->keep_alive;
            c->responding = true;
            if (head_only) {
                close(file.fd);
            } else {
                c->file_fd = file.fd;
                c->file_offset = 0;
                c->file_remaining = file.size;
            }
        }
    }
    log_request(req, status);
}

/* -------------------------------------------------------------------------
 * The per-connection state machine
 * ---------------------------------------------------------------------- */

/*
 * Moves a connection forward as far as it can go without blocking:
 * finish the current response, then read, drop any request body, and parse
 * and answer the next request (possibly one already buffered: pipelining).
 */
static void conn_handle(server_t *s, connection_t *c)
{
    for (;;) {
        if (c->responding) {
            int r = conn_flush(c);
            if (r < 0) {
                conn_close(s, c);
                return;
            }
            if (r == 0) {
                break; /* wait for EPOLLOUT */
            }
            c->responding = false;
            if (!c->keep_alive) {
                /* Lingering close: stop sending, but keep reading until the
                 * client closes. Closing with unread input would make the
                 * kernel send a reset, which can destroy the response we
                 * just sent before the client has read it. */
                shutdown(c->fd, SHUT_WR);
                c->closing = true;
            }
        }

        if (!c->peer_closed && conn_read(c) < 0) {
            conn_close(s, c);
            return;
        }

        if (c->closing) {
            c->in_len = 0; /* drop whatever the client still sends */
            if (c->peer_closed) {
                conn_close(s, c);
                return;
            }
            break;
        }

        if (c->discard > 0) {
            size_t n = c->discard < c->in_len ? c->discard : c->in_len;
            conn_consume(c, n);
            c->discard -= n;
            if (c->discard > 0) {
                if (c->peer_closed) {
                    conn_close(s, c);
                    return;
                }
                if (c->in_len == 0) {
                    break;
                }
                continue;
            }
        }

        if (c->in_len == 0) {
            c->request_started = 0;
            if (c->peer_closed) {
                conn_close(s, c);
                return;
            }
            break;
        }

        http_request_t req;
        parse_status_t status = http_parse_request(c->in, c->in_len, &req);
        if (status == PARSE_INCOMPLETE) {
            if (c->request_started == 0) {
                c->request_started = time(NULL);
            }
            if (c->peer_closed) {
                conn_close(s, c); /* the client gave up mid-request */
                return;
            }
            break;
        }
        c->request_started = 0;
        if (status == PARSE_ERROR) {
            /* Framing is lost after a bad request: answer and close. */
            printf("- - %d\n", req.error_status);
            queue_error(c, req.error_status, false, true, NULL);
            c->in_len = 0;
            continue;
        }
        queue_response(s, c, &req);
        conn_consume(c, req.head_length);
        c->discard = req.content_length;
    }

    if (conn_watch(s, c) < 0) {
        conn_close(s, c);
    }
}

/* Closes idle connections and answers slow request heads with 408. */
static void sweep_timeouts(server_t *s)
{
    time_t now = time(NULL);
    int limit = s->config->timeout_seconds;
    connection_t *c = s->list;
    while (c) {
        connection_t *next = c->next;
        if (!c->responding && !c->closing && c->request_started != 0 &&
            now - c->request_started >= limit) {
            printf("- - 408\n");
            queue_error(c, 408, false, true, NULL);
            c->in_len = 0;
            conn_handle(s, c);
        } else if (now - c->last_active >= limit) {
            conn_close(s, c);
        }
        c = next;
    }
}

static void accept_all(server_t *s, int listen_fd)
{
    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                perror("accept");
            }
            return;
        }
        if (fd >= MAX_FDS || make_socket_non_blocking(fd) < 0) {
            close(fd);
            continue;
        }
        connection_t *c = conn_new(s, fd);
        if (c == NULL) {
            close(fd);
            continue;
        }
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN | EPOLLET;
        ev.data.fd = fd;
        if (epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) {
            conn_close(s, c);
            continue;
        }
        /* Data may have arrived with the connection; edge-triggered epoll
         * would not report it again. */
        conn_handle(s, c);
    }
}

int server_run(const server_config_t *config)
{
    static server_t s; /* large (a pointer per possible fd): keep it off the stack */
    memset(&s, 0, sizeof(s));
    s.config = config;

    int listen_fd = make_listen_socket(config->port, config->backlog);
    if (listen_fd < 0) {
        return -1;
    }
    s.epoll_fd = epoll_create1(0);
    if (s.epoll_fd < 0) {
        perror("epoll_create1");
        close(listen_fd);
        return -1;
    }
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = listen_fd;
    if (epoll_ctl(s.epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
        perror("epoll_ctl");
        close(listen_fd);
        close(s.epoll_fd);
        return -1;
    }

    printf("Serving %s on port %s\n", config->root, config->port);
    fflush(stdout);

    struct epoll_event events[MAX_EVENTS];
    int status = 0;
    while (g_running) {
        /* Wake at least once a second to enforce timeouts. */
        int n = epoll_wait(s.epoll_fd, events, MAX_EVENTS, 1000);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("epoll_wait");
            status = -1;
            break;
        }
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == listen_fd) {
                accept_all(&s, listen_fd);
            } else if (fd >= 0 && fd < MAX_FDS && s.conns[fd] != NULL) {
                if (events[i].events & EPOLLERR) {
                    conn_close(&s, s.conns[fd]);
                } else {
                    conn_handle(&s, s.conns[fd]);
                }
            }
        }
        sweep_timeouts(&s);
    }

    printf("Shutting down\n");
    while (s.list) {
        conn_close(&s, s.list);
    }
    close(listen_fd);
    close(s.epoll_fd);
    return status;
}
