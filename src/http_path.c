#include "http_path.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int http_target_to_path(const char *target,
                        size_t len,
                        char *out,
                        size_t out_size,
                        bool *trailing_slash)
{
    /* Only origin-form targets ("/path") are served. */
    if (len == 0 || target[0] != '/') {
        return 400;
    }
    for (size_t i = 0; i < len; i++) {
        if (target[i] == '?' || target[i] == '#') {
            len = i;
            break;
        }
    }

    /* Decode %XX first, then split into segments. A decoded "/" would let
     * "%2e%2e%2f" act like "../", so it is rejected rather than split on. */
    char decoded[HTTP_PATH_MAX];
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        char c = target[i];
        if (c == '%') {
            if (i + 2 >= len) {
                return 400; /* "%" or "%4" at the end of the target */
            }
            int hi = hex_value(target[i + 1]);
            int lo = hex_value(target[i + 2]);
            if (hi < 0 || lo < 0) {
                return 400;
            }
            c = (char)(hi * 16 + lo);
            if (c == '\0' || c == '/') {
                return 400;
            }
            i += 2;
        }
        if (n + 1 >= sizeof(decoded)) {
            return 414;
        }
        decoded[n++] = c;
    }
    decoded[n] = '\0';
    *trailing_slash = n > 0 && decoded[n - 1] == '/';

    /* Walk the segments, keeping a stack of where each kept one starts. */
    size_t starts[HTTP_PATH_MAX / 2];
    size_t depth = 0;
    size_t used = 0;
    const char *p = decoded;
    while (*p) {
        while (*p == '/') {
            p++;
        }
        const char *seg = p;
        while (*p && *p != '/') {
            p++;
        }
        size_t seg_len = (size_t)(p - seg);
        if (seg_len == 0 || (seg_len == 1 && seg[0] == '.')) {
            continue;
        }
        if (seg_len == 2 && seg[0] == '.' && seg[1] == '.') {
            if (depth == 0) {
                return 403; /* would leave the document root */
            }
            used = starts[--depth];
            continue;
        }
        size_t sep = used > 0 ? 1 : 0;
        if (used + sep + seg_len + 1 > out_size) {
            return 414;
        }
        starts[depth++] = used;
        if (sep) {
            out[used++] = '/';
        }
        memcpy(out + used, seg, seg_len);
        used += seg_len;
    }
    out[used] = '\0';
    if (used == 0) {
        *trailing_slash = true; /* the root itself is a directory */
    }
    return 0;
}

/* Is resolved equal to root, or inside it? */
static bool inside_root(const char *root, const char *resolved)
{
    size_t len = strlen(root);
    if (strncmp(root, resolved, len) != 0) {
        return false;
    }
    return resolved[len] == '\0' || resolved[len] == '/' || (len == 1 && root[0] == '/');
}

static int status_for_errno(int err)
{
    if (err == ENOENT || err == ENOTDIR || err == ENAMETOOLONG) {
        return 404;
    }
    return 403;
}

int http_open_file(const char *root_real, const char *rel, bool trailing_slash, http_file_t *file)
{
    char joined[HTTP_PATH_MAX];
    if (snprintf(joined, sizeof(joined), "%s/%s", root_real, rel) >= (int)sizeof(joined)) {
        return 404;
    }

    /* realpath resolves every symbolic link, so the containment check below
     * sees where the file really is, not where its name points. */
    char resolved[PATH_MAX];
    if (realpath(joined, resolved) == NULL) {
        return status_for_errno(errno);
    }
    if (!inside_root(root_real, resolved)) {
        return 403;
    }

    struct stat st;
    if (stat(resolved, &st) != 0) {
        return status_for_errno(errno);
    }
    if (S_ISDIR(st.st_mode)) {
        if (!trailing_slash) {
            return 301; /* "/docs" -> "/docs/", so relative links resolve */
        }
        char index[PATH_MAX];
        if (snprintf(index, sizeof(index), "%s/index.html", resolved) >= (int)sizeof(index)) {
            return 404;
        }
        if (realpath(index, resolved) == NULL) {
            return status_for_errno(errno);
        }
        if (!inside_root(root_real, resolved) || stat(resolved, &st) != 0) {
            return 403;
        }
    } else if (trailing_slash) {
        return 404; /* "/file.txt/" names a directory that does not exist */
    }
    if (!S_ISREG(st.st_mode)) {
        return 403;
    }

    int fd = open(resolved, O_RDONLY);
    if (fd < 0) {
        return status_for_errno(errno);
    }
    /* Size from the open descriptor: the file may have changed since stat. */
    if (fstat(fd, &st) != 0) {
        close(fd);
        return 403;
    }
    file->fd = fd;
    file->size = st.st_size;
    snprintf(file->path, sizeof(file->path), "%s", resolved);
    return 200;
}
