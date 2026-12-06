/* Unit tests for src/http_response.c. */
#include "http_response.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_reason_phrases(void)
{
    assert(strcmp(http_reason_phrase(200), "OK") == 0);
    assert(strcmp(http_reason_phrase(404), "Not Found") == 0);
    assert(strcmp(http_reason_phrase(431), "Request Header Fields Too Large") == 0);
    assert(strcmp(http_reason_phrase(299), "Unknown") == 0);
}

static void test_mime_types(void)
{
    assert(strcmp(http_mime_type("/srv/index.html"), "text/html; charset=utf-8") == 0);
    assert(strcmp(http_mime_type("photo.JPG"), "image/jpeg") == 0);
    assert(strcmp(http_mime_type("app.wasm"), "application/wasm") == 0);
    assert(strcmp(http_mime_type("README"), "application/octet-stream") == 0);
    assert(strcmp(http_mime_type("/dir.d/file"), "application/octet-stream") == 0);
    assert(strcmp(http_mime_type("trailing."), "application/octet-stream") == 0);
}

static void test_format_head(void)
{
    char buf[512];
    /* 2024-01-02 03:04:05 UTC */
    int n = http_format_head(buf, sizeof(buf), 200, "text/plain", 42, true, NULL, 1704164645);
    assert(n > 0 && (size_t)n == strlen(buf));
    assert(strncmp(buf, "HTTP/1.1 200 OK\r\n", 17) == 0);
    assert(strstr(buf, "Date: Tue, 02 Jan 2024 03:04:05 GMT\r\n") != NULL);
    assert(strstr(buf, "Content-Length: 42\r\n") != NULL);
    assert(strstr(buf, "Connection: keep-alive\r\n") != NULL);
    assert(strcmp(buf + n - 4, "\r\n\r\n") == 0);

    n = http_format_head(buf, sizeof(buf), 405, "text/plain", 0, false, "Allow: GET, HEAD\r\n", 0);
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 405 Method Not Allowed\r\n") != NULL);
    assert(strstr(buf, "Allow: GET, HEAD\r\n\r\n") != NULL);
    assert(strstr(buf, "Connection: close\r\n") != NULL);

    /* Too small a buffer is reported, not overflowed. */
    char small[16];
    assert(http_format_head(small, sizeof(small), 200, "text/plain", 1, true, NULL, 0) == -1);
}

int main(void)
{
    test_reason_phrases();
    test_mime_types();
    test_format_head();
    printf("http_response tests passed\n");
    return 0;
}
