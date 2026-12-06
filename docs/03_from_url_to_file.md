# Chapter 03: From URL to File

The request target is a string the client chose. Turning it into a file path is the most security-sensitive code in the server: a mistake here lets anyone read any file the server process can read. `src/http_path.c` does it in two steps, and each step has one job.

```text
+---------------------+      +---------------------+      +-------------------+
| target              |      | clean relative path |      | open file inside  |
| /docs/../a%20b.txt  | ---> | a b.txt             | ---> | the document root |
+---------------------+      +---------------------+      +-------------------+
   http_target_to_path()         http_open_file()
```

## Step 1: a clean relative path

```c
int http_target_to_path(const char *target,
                        size_t len,
                        char *out,
                        size_t out_size,
                        bool *trailing_slash);
```

**Only origin-form targets.** A target must start with `/`. HTTP also allows absolute URLs (`GET http://host/path`) for proxies; this server is not a proxy, so anything else is `400`.

**Drop the query and fragment.** `/a.txt?download=1` names the file `a.txt`.

**Decode percent-escapes before looking at segments.** `%20` is a space, `%2e` is a dot. The order matters: if the server checked for `..` first and decoded afterwards, `/%2e%2e/etc/passwd` would pass the check and then become `/../etc/passwd`. Two decoded characters are refused outright: `%00`, because C strings would end there, and `%2f`, an encoded `/`, because it would let a single segment contain a path separator.

**Resolve the segments with a stack.** Empty segments (`//`) and `.` are skipped. `..` pops the last segment. A `..` with nothing to pop would climb above the document root, so the answer is `403 Forbidden` instead of quietly clamping it to the root:

```text
/docs/sub/../a.txt     ->  docs/a.txt
/./docs//a.txt         ->  docs/a.txt
/%2e%2e/etc/passwd     ->  403
/a%2fb                 ->  400
```

The result is a path relative to the root, with no `.` or `..` left, and a flag that says whether the target ended in `/`.

## Step 2: open the file, but only inside the root

A clean path is not enough. The document root may contain a symbolic link to `/etc`, and `docs/passwd` would then be a perfectly clean path to a file outside the root. `http_open_file` therefore asks the kernel where the file really is:

```c
/* realpath resolves every symbolic link, so the containment check below
 * sees where the file really is, not where its name points. */
char resolved[PATH_MAX];
if (realpath(joined, resolved) == NULL) {
    return status_for_errno(errno);
}
if (!inside_root(root_real, resolved)) {
    return 403;
}
```

The root itself was resolved with `realpath()` once at startup (`main.c`), so both strings are canonical and a prefix comparison is enough. The comparison checks the character after the prefix too: `/srv/www-private` starts with `/srv/www` but is not inside it.

A symbolic link that stays inside the root is still served. Only the destination matters.

## Directories

A directory is served through its `index.html`. But `/docs` and `/docs/` are different URLs to a browser: relative links in the page resolve against the directory of the URL, so `docs/index.html` served at `/docs` would load `style.css` from `/` instead of `/docs/`. The server therefore redirects:

```text
GET /docs      ->  301 Moved Permanently, Location: /docs/
GET /docs/     ->  200, the contents of docs/index.html
GET /a.txt/    ->  404 (a file is not a directory)
```

The redirect keeps the query string (`/docs?x=1` goes to `/docs/?x=1`).

## Errors map to statuses

| Situation | Status |
| :--- | :--- |
| Name does not exist (`ENOENT`, `ENOTDIR`) | 404 |
| Exists but cannot be read (`EACCES`), or is not a regular file | 403 |
| Resolves outside the root | 403 |
| Directory without `index.html` | 404 |

The file is opened read-only, and its size is taken from the open descriptor with `fstat`, not from the earlier `stat` call: if the file changed in between, the size must describe the file the server will actually send.

## What this does not protect against

There is a short window between `realpath()` and `open()` in which someone with write access to the document root could swap a file for a symbolic link. Closing that window needs `openat2()` with `RESOLVE_BENEATH`, a Linux-specific call; this guide keeps the portable version and notes the gap. The usual deployment rule applies either way: serve a directory that untrusted users cannot write to.
