/* http-server-c: serves the files under a directory over HTTP/1.1. */
#include "server.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p port] [-r root] [-t timeout_seconds]\n"
            "  -p  port to listen on (default 8080)\n"
            "  -r  directory to serve (default: current directory)\n"
            "  -t  close idle connections after this many seconds (default 10)\n",
            prog);
}

static int install_signals(void)
{
    struct sigaction stop;
    memset(&stop, 0, sizeof(stop));
    stop.sa_handler = server_stop_signal_handler;
    sigemptyset(&stop.sa_mask);
    if (sigaction(SIGINT, &stop, NULL) < 0 || sigaction(SIGTERM, &stop, NULL) < 0) {
        return -1;
    }
    /* Writing to a client that has gone away must return EPIPE, not kill us. */
    struct sigaction ignore;
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    return sigaction(SIGPIPE, &ignore, NULL);
}

int main(int argc, char *argv[])
{
    const char *port = "8080";
    const char *root = ".";
    long timeout = 10;
    int opt;

    while ((opt = getopt(argc, argv, "p:r:t:h")) != -1) {
        switch (opt) {
            case 'p':
                port = optarg;
                break;
            case 'r':
                root = optarg;
                break;
            case 't': {
                char *end = NULL;
                timeout = strtol(optarg, &end, 10);
                if (end == optarg || *end != '\0' || timeout < 1 || timeout > 3600) {
                    fprintf(stderr, "invalid timeout: %s\n", optarg);
                    return EXIT_FAILURE;
                }
                break;
            }
            default:
                usage(argv[0]);
                return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (optind != argc) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    /* Resolve the root once: every served path is checked against it. */
    char root_real[PATH_MAX];
    struct stat st;
    if (realpath(root, root_real) == NULL || stat(root_real, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "not a directory: %s\n", root);
        return EXIT_FAILURE;
    }

    if (install_signals() < 0) {
        perror("sigaction");
        return EXIT_FAILURE;
    }
    /* One log line per request, written as it happens. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    server_config_t config = {
        .port = port,
        .root = root_real,
        .timeout_seconds = (int)timeout,
        .backlog = 128,
    };
    return server_run(&config) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
