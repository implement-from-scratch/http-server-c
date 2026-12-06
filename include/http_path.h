#ifndef HTTP_PATH_H
#define HTTP_PATH_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define HTTP_PATH_MAX 4096

/*
 * Turns a request target ("/docs/../a%20b.html?x=1") into a clean path
 * relative to the document root ("a b.html"):
 *   - the query and fragment are dropped,
 *   - %XX escapes are decoded (a decoded NUL or '/' is rejected),
 *   - empty and "." segments are removed, ".." removes the previous segment.
 * *trailing_slash is set when the target names a directory ("/docs/").
 * Returns 0 on success, or the HTTP status to answer with: 400 for a
 * malformed target, 403 for one that climbs above the root, 414 if too long.
 */
int http_target_to_path(const char *target,
                        size_t len,
                        char *out,
                        size_t out_size,
                        bool *trailing_slash);

/* A file chosen to answer a request. */
typedef struct {
    int fd;
    off_t size;
    char path[HTTP_PATH_MAX]; /* resolved path, used to pick the MIME type */
} http_file_t;

/*
 * Opens the file for a clean relative path under root_real, which must
 * itself be a path returned by realpath(). A directory serves its index.html.
 * Returns 200 with file->fd open, 301 when a directory was asked for without
 * a trailing slash, 403 when the file resolves outside the root (for example
 * through a symbolic link) or cannot be read, 404 when it does not exist.
 */
int http_open_file(const char *root_real, const char *rel, bool trailing_slash, http_file_t *file);

#endif /* HTTP_PATH_H */
