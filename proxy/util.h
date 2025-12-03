#ifndef UTIL_H
#define UTIL_H

#include <sys/types.h>
#include <unistd.h>
#include <stddef.h>

/* Create a listening TCP socket bound to the given port (as a string).
 * Returns fd on success, -1 on failure.
 */
int create_listen_socket(const char *port);

/* Connect to host:port over TCP.
 * host and port are strings (e.g., "example.com", "80").
 * Returns fd on success, -1 on failure.
 */
int connect_tcp(const char *host, const char *port);

/* Read a single line terminated by '\n' (handles "\r\n" and "\n").
 * Returns number of bytes read, 0 on EOF (no data), or -1 on error.
 * buf is always NUL-terminated when return > 0.
 */
ssize_t read_line_crlf(int fd, char *buf, size_t len);

/* Read exactly n bytes unless EOF or error.
 * Returns number of bytes read (<= n), or -1 on error.
 */
ssize_t read_n(int fd, void *buf, size_t n);

/* Write exactly n bytes unless error.
 * Returns n on success, -1 on error.
 */
ssize_t write_n(int fd, const void *buf, size_t n);

#endif /* UTIL_H */
