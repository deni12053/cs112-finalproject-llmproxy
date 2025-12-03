#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <errno.h>

#include "util.h"
#include "http.h"
#include "https.h"

#include <openssl/ssl.h>
#include <openssl/err.h>

/* Simple SIGCHLD handler: reap children so we don't accumulate zombies */
static void sigchld_handler(int sig)
{
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        /* no-op */
    }
}

static void init_openssl(void)
{
    SSL_load_error_strings();
    OpenSSL_add_ssl_algorithms();
}

static void cleanup_openssl(void)
{
    EVP_cleanup();
}

int main(int argc, char *argv[])
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <port> <ca_cert_path> <ca_key_path>\n", argv[0]);
        return 1;
    }

    const char *port         = argv[1];
    const char *ca_cert_path = argv[2];
    const char *ca_key_path  = argv[3];

    init_openssl();

    int listen_fd = create_listen_socket(port);
    if (listen_fd < 0) {
        fprintf(stderr, "Failed to create listen socket on port %s\n", port);
        cleanup_openssl();
        return 1;
    }

    /* Install SIGCHLD handler to reap children */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, NULL) < 0) {
        perror("sigaction");
        close(listen_fd);
        cleanup_openssl();
        return 1;
    }

    fprintf(stderr, "Proxy listening on port %s\n", port);

    for (;;) {
        struct sockaddr_storage addr;
        socklen_t addrlen = sizeof(addr);

        int client_fd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
        if (client_fd < 0) {
            if (errno == EINTR) {
                /* Interrupted by signal; retry accept */
                continue;
            }
            perror("accept");
            continue;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            close(client_fd);
            continue;
        } else if (pid == 0) {
            /* Child process: handle this client */
            close(listen_fd);

            char peek_buf[16];
            ssize_t n = recv(client_fd, peek_buf, sizeof(peek_buf) - 1, MSG_PEEK);
            if (n <= 0) {
                close(client_fd);
                _exit(0);
            }
            peek_buf[n] = '\0';

            if (n >= 7 && strncmp(peek_buf, "CONNECT", 7) == 0) {
                /* HTTPS: handle CONNECT with MITM in https.c. */
                (void)handle_connect(client_fd, ca_cert_path, ca_key_path);
            } else {
                /* Plain HTTP. */
                (void)handle_http_client(client_fd);
            }

            close(client_fd);
            _exit(0);
        } else {
            /* Parent: close client FD and go back to accept loop */
            close(client_fd);
        }
    }

    /* Normally unreachable */
    close(listen_fd);
    cleanup_openssl();
    return 0;
}
