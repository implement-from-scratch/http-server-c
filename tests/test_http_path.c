/* Unit tests for src/http_path.c. */
#include "http_path.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int to_path(const char *target, char *out, bool *slash)
{
    return http_target_to_path(target, strlen(target), out, HTTP_PATH_MAX, slash);
}

static void expect_path(const char *target, const char *expected, bool expected_slash)
{
    char out[HTTP_PATH_MAX];
    bool slash = false;
    int status = to_path(target, out, &slash);
    if (status != 0 || strcmp(out, expected) != 0 || slash != expected_slash) {
        fprintf(stderr, "%s -> status %d, '%s', slash %d\n", target, status, out, slash);
        assert(0);
    }
}

static void expect_status(const char *target, int expected)
{
    char out[HTTP_PATH_MAX];
    bool slash = false;
    int status = to_path(target, out, &slash);
    if (status != expected) {
        fprintf(stderr, "%s -> status %d, expected %d\n", target, status, expected);
        assert(0);
    }
}

static void test_normalization(void)
{
    expect_path("/", "", true);
    expect_path("/index.html", "index.html", false);
    expect_path("/docs/", "docs", true);
    expect_path("//docs///a.txt", "docs/a.txt", false);
    expect_path("/./docs/./a.txt", "docs/a.txt", false);
    expect_path("/docs/sub/../a.txt", "docs/a.txt", false);
    expect_path("/a%20b.txt", "a b.txt", false);
    expect_path("/a.txt?download=1#top", "a.txt", false);
    expect_path("/docs/..", "", true); /* resolves to the root, a directory */
}

static void test_rejections(void)
{
    expect_status("index.html", 400); /* not origin-form */
    expect_status("", 400);
    expect_status("/..", 403); /* above the root */
    expect_status("/docs/../../etc/passwd", 403);
    expect_status("/%2e%2e/etc/passwd", 403); /* encoded dots are still dots */
    expect_status("/a%2fb", 400);             /* encoded slash */
    expect_status("/a%00b", 400);             /* encoded NUL */
    expect_status("/a%zz", 400);              /* bad escape */
    expect_status("/a%4", 400);               /* truncated escape */
    expect_status("/a%", 400);
}

static char root[PATH_MAX];

static void write_file(const char *rel, const char *content)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(content, f);
    fclose(f);
}

static int open_status(const char *rel, bool slash, http_file_t *file)
{
    int status = http_open_file(root, rel, slash, file);
    if (status == 200) {
        close(file->fd);
    }
    return status;
}

static void test_open_files(void)
{
    char tmpl[] = "/tmp/http-path-test-XXXXXX";
    assert(mkdtemp(tmpl) != NULL);
    assert(realpath(tmpl, root) != NULL);

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/docs", root);
    assert(mkdir(path, 0755) == 0);
    snprintf(path, sizeof(path), "%s/empty", root);
    assert(mkdir(path, 0755) == 0);
    write_file("hello.txt", "hello\n");
    write_file("docs/index.html", "<h1>docs</h1>\n");

    /* A symbolic link that leads outside the root must not be followed. */
    char outside[] = "/tmp/http-path-outside-XXXXXX";
    assert(mkdtemp(outside) != NULL);
    char secret[PATH_MAX];
    snprintf(secret, sizeof(secret), "%s/secret.txt", outside);
    FILE *f = fopen(secret, "w");
    assert(f != NULL);
    fputs("secret\n", f);
    fclose(f);
    snprintf(path, sizeof(path), "%s/escape.txt", root);
    assert(symlink(secret, path) == 0);
    /* A link that stays inside the root is fine. */
    snprintf(path, sizeof(path), "%s/alias.txt", root);
    assert(symlink("hello.txt", path) == 0);

    http_file_t file;
    assert(http_open_file(root, "hello.txt", false, &file) == 200);
    assert(file.size == 6);
    close(file.fd);
    assert(open_status("docs", true, &file) == 200); /* serves docs/index.html */
    assert(strstr(file.path, "docs/index.html") != NULL);
    assert(open_status("docs", false, &file) == 301); /* needs the trailing slash */
    assert(open_status("missing.txt", false, &file) == 404);
    assert(open_status("hello.txt", true, &file) == 404); /* a file is not a directory */
    assert(open_status("empty", true, &file) == 404);     /* no index.html */
    assert(open_status("escape.txt", false, &file) == 403);
    assert(open_status("alias.txt", false, &file) == 200);

    /* Clean up the temporary directories. */
    char cmd[PATH_MAX * 2 + 32];
    snprintf(cmd, sizeof(cmd), "rm -r '%s' '%s'", root, outside);
    assert(system(cmd) == 0);
}

int main(void)
{
    test_normalization();
    test_rejections();
    test_open_files();
    printf("http_path tests passed\n");
    return 0;
}
