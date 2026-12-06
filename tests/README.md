# Tests

- `test_http_parser.c`, `test_http_path.c`, `test_http_response.c`: unit
  tests, one program each, using `CHECK` from `check.h` (it evaluates its
  condition even when `NDEBUG` is set).
- `integration.sh` + `integration.py`: start the real server on a generated
  document root and talk HTTP to it over raw sockets (pipelining, partial
  requests, malformed requests, path escapes, large files, timeouts), then
  stop it with SIGINT and require a clean exit.

```bash
make test                     # unit tests
make test-one T=http_parser   # one unit test
make integration-test         # needs python3
```
