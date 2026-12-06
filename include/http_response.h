#ifndef HTTP_RESPONSE_H
#define HTTP_RESPONSE_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/* "Not Found" for 404, and so on. "Unknown" for codes this server never sends. */
const char *http_reason_phrase(int status);

/* Content-Type for a file name, from its extension. */
const char *http_mime_type(const char *path);

/*
 * Writes a status line and headers, ending with the blank line, into buf.
 * extra_headers is NULL or a string of complete "Name: value\r\n" lines.
 * Returns the number of bytes written, or -1 if they do not fit.
 */
int http_format_head(char *buf,
                     size_t size,
                     int status,
                     const char *content_type,
                     unsigned long long content_length,
                     bool keep_alive,
                     const char *extra_headers,
                     time_t now);

#endif /* HTTP_RESPONSE_H */
