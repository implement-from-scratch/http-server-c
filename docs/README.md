# http-server-c Documentation

This guide turns the echo server from [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c)
into an HTTP/1.1 server that serves files from a directory. Read the chapters
in order; each one explains one part of the code and names the file it lives in.

## Part 1: Speaking HTTP

1. [HTTP on the Wire](./01_http_on_the_wire.md): what a request and a response look like as bytes, and how this server is laid out.
2. [Parsing Requests](./02_parsing_requests.md): finding the end of a request, the request line, headers, and the limits that protect the server (`src/http_parser.c`).
3. [From URL to File](./03_from_url_to_file.md): decoding the target, removing `..`, and refusing paths and symbolic links that leave the document root (`src/http_path.c`).
4. [Writing Responses](./04_writing_responses.md): the status line, headers, MIME types, `HEAD`, and error pages (`src/http_response.c`).

## Part 2: The Event Loop

5. [Sending Files with sendfile](./05_sending_files.md): copying a file to a socket without a user-space buffer, and resuming partial sends (`src/server.c`).
6. [Keep-Alive and Pipelining](./06_keep_alive_and_pipelining.md): many requests on one connection, leftover bytes, and request bodies (`src/server.c`).
7. [Timeouts and Closing](./07_timeouts_and_closing.md): idle connections, slow requests, and closing without losing the last response (`src/server.c`).

## Part 3: Proving It Works

8. [Testing the Server](./08_testing_the_server.md): unit tests for the pure parts and an integration test that speaks raw HTTP to the real server (`tests/`).
