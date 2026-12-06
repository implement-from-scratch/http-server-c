#ifndef SERVER_H
#define SERVER_H

typedef struct {
    const char *port;    /* "8080" */
    const char *root;    /* document root, already resolved with realpath() */
    int timeout_seconds; /* idle connections and slow request heads */
    int backlog;         /* listen() backlog */
} server_config_t;

/*
 * Serves files from config->root until SIGINT or SIGTERM.
 * Returns 0 after a clean shutdown, -1 if the server could not start.
 */
int server_run(const server_config_t *config);

/* Signal handler: asks server_run to stop. Async-signal-safe. */
void server_stop_signal_handler(int sig);

#endif /* SERVER_H */
