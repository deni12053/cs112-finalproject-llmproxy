#define _POSIX_C_SOURCE 200112L
#include "http.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   // for strcasecmp, strncasecmp
#include <unistd.h>

/* Parse:
 *   METHOD URL VERSION
 * e.g.
 *   GET http://example.com/ HTTP/1.1
 */
static int parse_request_line(const char *line,
                              char *method,
                              char *url,
                              char *version)
{
    if (sscanf(line, "%15s %2047s %15s", method, url, version) != 3) {
        return -1;
    }
    return 0;
}

/* Extract host and port from absolute URL or Host header.
 * host and port are always NUL-terminated and non-empty on success.
 */
static void extract_host_port(const char *url,
                              const char *host_header,
                              char *host, size_t hlen,
                              char *port, size_t plen)
{
    const char *p_host = NULL;

    host[0] = '\0';
    port[0] = '\0';

    /* Prefer absolute URL if present. */
    if (strncmp(url, "http://", 7) == 0) {
        p_host = url + 7;
        const char *slash = strchr(p_host, '/');
        if (slash) {
            size_t hostlen = (size_t)(slash - p_host);
            const char *colon = memchr(p_host, ':', hostlen);

            if (colon) {
                /* host:port */
                size_t base_len = (size_t)(colon - p_host);
                if (base_len >= hlen) base_len = hlen - 1;
                memcpy(host, p_host, base_len);
                host[base_len] = '\0';

                /* copy port */
                size_t port_len = hostlen - base_len - 1;
                if (port_len >= plen) port_len = plen - 1;
                memcpy(port, colon + 1, port_len);
                port[port_len] = '\0';
                return;
            } else {
                /* host only, default port 80 */
                size_t copy_len = hostlen;
                if (copy_len >= hlen) copy_len = hlen - 1;
                memcpy(host, p_host, copy_len);
                host[copy_len] = '\0';

                strncpy(port, "80", plen);
                port[plen - 1] = '\0';
                return;
            }
        }
    }

    /* Fallback to Host header. */
    if (host_header && *host_header) {
        p_host = host_header;
        const char *colon = strchr(p_host, ':');
        if (colon) {
            size_t base_len = (size_t)(colon - p_host);
            if (base_len >= hlen) base_len = hlen - 1;
            memcpy(host, p_host, base_len);
            host[base_len] = '\0';

            size_t port_len = strlen(colon + 1);
            if (port_len >= plen) port_len = plen - 1;
            memcpy(port, colon + 1, port_len);
            port[port_len] = '\0';
        } else {
            size_t copy_len = strlen(p_host);
            if (copy_len >= hlen) copy_len = hlen - 1;
            memcpy(host, p_host, copy_len);
            host[copy_len] = '\0';

            strncpy(port, "80", plen);
            port[plen - 1] = '\0';
        }
    } else {
        /* Last-resort defaults. */
        strncpy(host, "localhost", hlen);
        host[hlen - 1] = '\0';
        strncpy(port, "80", plen);
        port[plen - 1] = '\0';
    }
}

int handle_http_client(int client_fd)
{
    char line[4096];
    char method[16], url[2048], version[16];
    char host_header[1024] = "";
    char headers_buf[16384];
    size_t headers_len = 0;

    /* Read request line */
    ssize_t n = read_line_crlf(client_fd, line, sizeof(line));
    if (n <= 0) return -1;

    if (parse_request_line(line, method, url, version) != 0) {
        return -1;
    }

    if (strcasecmp(method, "GET") != 0) {
        /* Only implement GET for now. */
        const char *resp =
            "HTTP/1.1 501 Not Implemented\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return 0;
    }

    /* Read headers until blank line. */
    while ((n = read_line_crlf(client_fd, line, sizeof(line))) > 0) {
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
        if (headers_len + (size_t)n < sizeof(headers_buf)) {
            memcpy(headers_buf + headers_len, line, (size_t)n);
            headers_len += (size_t)n;
        }
        if (strncasecmp(line, "Host:", 5) == 0) {
            const char *p = line + 5;
            while (*p == ' ' || *p == '\t') p++;
            size_t len = strlen(p);
            while (len > 0 &&
                   (p[len - 1] == '\r' || p[len - 1] == '\n')) {
                len--;
            }
            if (len >= sizeof(host_header)) len = sizeof(host_header) - 1;
            memcpy(host_header, p, len);
            host_header[len] = '\0';
        }
    }
    headers_buf[headers_len] = '\0';

    char host[512] = "";
    char port[16]  = "";
    extract_host_port(url, host_header, host, sizeof(host), port, sizeof(port));

    int server_fd = connect_tcp(host, port);
    if (server_fd < 0) {
        const char *resp =
            "HTTP/1.1 502 Bad Gateway\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return 0;
    }

    /* Reconstruct a relative path if URL was absolute. */
    const char *path = url;
    if (strncmp(url, "http://", 7) == 0) {
        const char *slash = strchr(url + 7, '/');
        path = slash ? slash : "/";
    }

    /* Send request line and headers to server */
    char reqbuf[4096];
    int req_len = snprintf(reqbuf, sizeof(reqbuf),
                           "%s %s %s\r\n", method, path, version);
    if (req_len < 0 || req_len >= (int)sizeof(reqbuf)) {
        close(server_fd);
        return -1;
    }
    (void)write_n(server_fd, reqbuf, (size_t)req_len);
    (void)write_n(server_fd, headers_buf, headers_len);
    (void)write_n(server_fd, "\r\n", 2);

    /* ---- RESPONSE PATH WITH X-Proxy: CS112 INJECTION ---- */

    /* 1) Read and forward status line */
    char resp_line[4096];
    n = read_line_crlf(server_fd, resp_line, sizeof(resp_line));
    if (n <= 0) {
        close(server_fd);
        return 0;
    }
    /* Forward status line unchanged */
    if (write_n(client_fd, resp_line, (size_t)n) < 0) {
        close(server_fd);
        return 0;
    }

    /* 2) Read and forward headers; insert X-Proxy before blank line */
    const char *proxy_header = "X-Proxy: CS112\r\n";
    for (;;) {
        n = read_line_crlf(server_fd, line, sizeof(line));
        if (n <= 0) {
            close(server_fd);
            return 0;
        }

        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            /* Insert our header, then the blank line */
            if (write_n(client_fd, proxy_header, strlen(proxy_header)) < 0) {
                close(server_fd);
                return 0;
            }
            if (write_n(client_fd, line, (size_t)n) < 0) {
                close(server_fd);
                return 0;
            }
            break;
        }

        /* Forward this header line as-is */
        if (write_n(client_fd, line, (size_t)n) < 0) {
            close(server_fd);
            return 0;
        }
    }

    /* 3) Stream body as raw bytes */
    char buf[8192];
    while ((n = read(server_fd, buf, sizeof(buf))) > 0) {
        if (write_n(client_fd, buf, (size_t)n) < 0) break;
    }

    close(server_fd);
    return 0;
}
