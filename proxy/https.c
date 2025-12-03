#define _POSIX_C_SOURCE 200112L
#include "https.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>     // strcasecmp, strncasecmp
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <sys/types.h>

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/bn.h>

/* NEW: libcurl to talk to Flask backend */
#include <curl/curl.h>

/* ====================== Small helpers ====================== */

/* Simple ASCII case-insensitive equality check. */
static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        ca = (unsigned char)tolower(ca);
        cb = (unsigned char)tolower(cb);
        if (ca != cb) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

/* Simple parsing of CONNECT line:
 *   CONNECT host:port HTTP/1.1
 */
static int parse_connect_line(const char *line,
                              char *host, size_t hlen,
                              char *port, size_t plen)
{
    char method[16], target[1024], version[16];
    if (sscanf(line, "%15s %1023s %15s", method, target, version) != 3)
        return -1;

    if (!ci_equal(method, "CONNECT"))
        return -1;

    char *colon = strchr(target, ':');
    if (!colon) return -1;

    size_t hostlen = (size_t)(colon - target);
    if (hostlen >= hlen) hostlen = hlen - 1;
    memcpy(host, target, hostlen);
    host[hostlen] = '\0';

    size_t portlen = strlen(colon + 1);
    if (portlen >= plen) portlen = plen - 1;
    memcpy(port, colon + 1, portlen);
    port[portlen] = '\0';

    return 0;
}

/* ====================== TLS + X509 global state ====================== */

static X509     *g_ca_cert    = NULL;
static EVP_PKEY *g_ca_key     = NULL;
static EVP_PKEY *g_leaf_pkey  = NULL;  /* shared key for all leaf certs */
static SSL_CTX  *g_client_ctx = NULL;  /* proxy -> upstream server */

static int load_ca_material(const char *ca_cert_path,
                            const char *ca_key_path)
{
    if (g_ca_cert && g_ca_key && g_leaf_pkey && g_client_ctx) {
        return 0; /* already loaded */
    }

    FILE *f = fopen(ca_cert_path, "r");
    if (!f) {
        perror("fopen ca_cert");
        return -1;
    }
    g_ca_cert = PEM_read_X509(f, NULL, NULL, NULL);
    fclose(f);
    if (!g_ca_cert) {
        fprintf(stderr, "PEM_read_X509 failed\n");
        return -1;
    }

    f = fopen(ca_key_path, "r");
    if (!f) {
        perror("fopen ca_key");
        return -1;
    }
    g_ca_key = PEM_read_PrivateKey(f, NULL, NULL, NULL);
    fclose(f);
    if (!g_ca_key) {
        fprintf(stderr, "PEM_read_PrivateKey failed\n");
        return -1;
    }

    /* Generate one RSA keypair that all leaf certs will use. */
    g_leaf_pkey = EVP_PKEY_new();
    if (!g_leaf_pkey) return -1;

    RSA *rsa = RSA_new();
    BIGNUM *bn = BN_new();
    if (!rsa || !bn) return -1;

    if (!BN_set_word(bn, RSA_F4)) return -1;
    if (!RSA_generate_key_ex(rsa, 2048, bn, NULL)) return -1;
    BN_free(bn);

    if (!EVP_PKEY_assign_RSA(g_leaf_pkey, rsa)) {
        RSA_free(rsa);
        return -1;
    }
    /* g_leaf_pkey now owns rsa */

    /* Create client-side SSL_CTX once. */
    g_client_ctx = SSL_CTX_new(TLS_client_method());
    if (!g_client_ctx) {
        fprintf(stderr, "SSL_CTX_new(TLS_client_method) failed\n");
        return -1;
    }

    return 0;
}

/* Create a leaf certificate for this host, signed by g_ca_key.
 * Uses the shared g_leaf_pkey as the leaf's key.
 */
static X509 *create_leaf_cert_for_host(const char *host)
{
    if (!g_ca_cert || !g_ca_key || !g_leaf_pkey) return NULL;

    X509 *cert = X509_new();
    if (!cert) return NULL;

    /* version 3 (index 2 means v3) */
    if (!X509_set_version(cert, 2)) {
        X509_free(cert);
        return NULL;
    }

    /* simple serial number (not cryptographically random) */
    ASN1_INTEGER *serial = X509_get_serialNumber(cert);
    if (!ASN1_INTEGER_set(serial, (long)rand())) {
        X509_free(cert);
        return NULL;
    }

    /* validity: now to now + 365 days */
    if (!X509_gmtime_adj(X509_get_notBefore(cert), 0) ||
        !X509_gmtime_adj(X509_get_notAfter(cert), 60L * 60L * 24L * 365L)) {
        X509_free(cert);
        return NULL;
    }

    /* subject name with CN = host */
    X509_NAME *subj = X509_NAME_new();
    if (!subj) {
        X509_free(cert);
        return NULL;
    }
    if (!X509_NAME_add_entry_by_txt(subj, "CN", MBSTRING_ASC,
                                    (const unsigned char *)host, -1, -1, 0)) {
        X509_NAME_free(subj);
        X509_free(cert);
        return NULL;
    }
    if (!X509_set_subject_name(cert, subj)) {
        X509_NAME_free(subj);
        X509_free(cert);
        return NULL;
    }
    X509_NAME_free(subj);

    /* issuer is the CA's subject */
    if (!X509_set_issuer_name(cert, X509_get_subject_name(g_ca_cert))) {
        X509_free(cert);
        return NULL;
    }

    /* public key: our shared leaf key */
    if (!X509_set_pubkey(cert, g_leaf_pkey)) {
        X509_free(cert);
        return NULL;
    }

    /* sign with CA key */
    if (!X509_sign(cert, g_ca_key, EVP_sha256())) {
        X509_free(cert);
        return NULL;
    }

    return cert;
}

/* ====================== SSL helpers ====================== */

/* SSL helper: read a line terminated by '\n' over TLS. */
static ssize_t ssl_read_line_crlf(SSL *ssl, char *buf, size_t len)
{
    size_t i = 0;
    char c;
    int n;

    if (len == 0) return -1;

    while (i < len - 1) {
        n = SSL_read(ssl, &c, 1);
        if (n == 0) { /* EOF / close_notify */
            if (i == 0) return 0;
            break;
        }
        if (n < 0) {
            int err = SSL_get_error(ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                continue;
            }
            return -1;
        }
        buf[i++] = c;
        if (c == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

/* SSL helper: write exactly n bytes (or fail). */
static ssize_t ssl_write_n(SSL *ssl, const void *buf, size_t n)
{
    size_t total = 0;
    const unsigned char *p = buf;

    while (total < n) {
        int w = SSL_write(ssl, p + total, (int)(n - total));
        if (w <= 0) {
            int err = SSL_get_error(ssl, w);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
                continue;
            return -1;
        }
        total += (size_t)w;
    }
    return (ssize_t)total;
}

/* ====================== libcurl: talk to backend ====================== */

struct curl_buf {
    char *data;
    size_t len;
};

static size_t curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    size_t total = size * nmemb;
    struct curl_buf *b = userdata;

    char *newmem = realloc(b->data, b->len + total);
    if (!newmem) return 0;

    b->data = newmem;
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    return total;
}

static char *call_backend_modify_html(const char *html, const char *url)
{
    static int curl_inited = 0;
    if (!curl_inited) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        curl_inited = 1;
    }

    CURL *curl = curl_easy_init();
    if (!curl) return NULL;

    struct curl_buf out = {0};

    char endpoint[2048];
    snprintf(endpoint, sizeof(endpoint),
             "http://127.0.0.1:5007/summarize?url=%s", url ? url : "unknown");

    curl_easy_setopt(curl, CURLOPT_URL, endpoint);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, html);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(html));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || out.len == 0) {
        free(out.data);
        return NULL;
    }

    char *final = malloc(out.len + 1);
    if (!final) {
        free(out.data);
        return NULL;
    }
    memcpy(final, out.data, out.len);
    final[out.len] = '\0';
    free(out.data);
    return final;
}

/* ====================== MITM core: one HTTPS request ====================== */

/* For HTML + non-chunked responses: buffer the body, call backend, inject.
 * For all others: stream through, only injecting X-Proxy header.
 */
static int https_mitm_once(SSL *ssl_client, SSL *ssl_server)
{
    char req_line[4096];
    char line[4096];
    ssize_t n;

    /* -------- READ REQUEST LINE FROM CLIENT -------- */
    n = ssl_read_line_crlf(ssl_client, req_line, sizeof(req_line));
    if (n <= 0) return -1;

    /* Parse method + path for a nicer URL (optional) */
    char method[16], path[2048], version[32];
    method[0] = path[0] = version[0] = '\0';
    if (sscanf(req_line, "%15s %2047s %31s", method, path, version) != 3) {
        /* Just forward if parsing fails */
        strncpy(path, "/", sizeof(path));
    }

    char host_header[1024] = "";
    char req_headers_buf[16384];
    size_t req_headers_len = 0;

    /* -------- READ REQUEST HEADERS -------- */
    for (;;) {
        n = ssl_read_line_crlf(ssl_client, line, sizeof(line));
        if (n <= 0) return -1;

        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            break;
        }

        /* capture Host: */
        if (strncasecmp(line, "Host:", 5) == 0) {
            const char *p = line + 5;
            while (*p == ' ' || *p == '\t') p++;
            size_t len = strlen(p);
            while (len > 0 && (p[len-1] == '\r' || p[len-1] == '\n')) len--;
            if (len >= sizeof(host_header)) len = sizeof(host_header) - 1;
            memcpy(host_header, p, len);
            host_header[len] = '\0';
        }

        if (req_headers_len + (size_t)n < sizeof(req_headers_buf)) {
            memcpy(req_headers_buf + req_headers_len, line, (size_t)n);
            req_headers_len += (size_t)n;
        }
    }

    /* -------- FORWARD REQUEST TO UPSTREAM SERVER -------- */
    if (ssl_write_n(ssl_server, req_line, strlen(req_line)) < 0)
        return -1;
    if (req_headers_len > 0 &&
        ssl_write_n(ssl_server, req_headers_buf, req_headers_len) < 0)
        return -1;
    if (ssl_write_n(ssl_server, "\r\n", 2) < 0)
        return -1;

    /* (We assume GET-like requests with no body.) */

    /* -------- READ RESPONSE STATUS LINE -------- */
    char status_line[4096];
    n = ssl_read_line_crlf(ssl_server, status_line, sizeof(status_line));
    if (n <= 0) return -1;

    /* -------- READ RESPONSE HEADERS FROM SERVER -------- */
    int is_html = 0;
    int is_chunked = 0;
    long content_length = -1;

    /* We'll store raw header lines in this buffer (without final blank) */
    char resp_headers[32768];
    size_t resp_hlen = 0;

    for (;;) {
        n = ssl_read_line_crlf(ssl_server, line, sizeof(line));
        if (n <= 0) return -1;

        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            /* end of headers */
            break;
        }

        if (strncasecmp(line, "Content-Type:", 13) == 0 &&
            strstr(line, "text/html") != NULL) {
            is_html = 1;
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 &&
                   strcasestr(line, "chunked") != NULL) {
            is_chunked = 1;
        } else if (strncasecmp(line, "Content-Length:", 15) == 0) {
            content_length = atol(line + 15);
            /* We will NOT copy this line; we'll rewrite it later if we modify. */
            continue;
        }

        /* Store this header line as-is */
        if (resp_hlen + (size_t)n < sizeof(resp_headers)) {
            memcpy(resp_headers + resp_hlen, line, (size_t)n);
            resp_hlen += (size_t)n;
        }
    }

    /* If not HTML or chunked, just stream through (simple pass-through case) */
    if (!is_html || is_chunked) {
        /* Write status + original headers + injected X-Proxy + blank line */
        const char *proxy_header = "X-Proxy: CS112\r\n";

        if (ssl_write_n(ssl_client, status_line, strlen(status_line)) < 0)
            return -1;
        if (ssl_write_n(ssl_client, resp_headers, resp_hlen) < 0)
            return -1;
        if (ssl_write_n(ssl_client, proxy_header, strlen(proxy_header)) < 0)
            return -1;
        if (ssl_write_n(ssl_client, "\r\n", 2) < 0)
            return -1;

        /* Now stream body as raw bytes */
        char buf[8192];
        for (;;) {
            n = SSL_read(ssl_server, buf, (int)sizeof(buf));
            if (n == 0) break;
            if (n < 0) {
                int err = SSL_get_error(ssl_server, (int)n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
                    continue;
                break;
            }
            if (ssl_write_n(ssl_client, buf, (size_t)n) < 0)
                break;
        }
        return 0;
    }

    /* -------- HTML, not chunked: buffer body -------- */

    char *body = NULL;
    size_t blen = 0;

    if (content_length > 0) {
        body = malloc((size_t)content_length + 1);
        if (!body) return -1;
        size_t got = 0;
        while (got < (size_t)content_length) {
            n = SSL_read(ssl_server, body + got, (int)((size_t)content_length - got));
            if (n <= 0) break;
            got += (size_t)n;
        }
        blen = got;
    } else {
        /* No Content-Length: read until close */
        body = NULL;
        blen = 0;
        for (;;) {
            char tmp[4096];
            n = SSL_read(ssl_server, tmp, sizeof(tmp));
            if (n == 0) break;
            if (n < 0) {
                int err = SSL_get_error(ssl_server, (int)n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
                    continue;
                break;
            }
            char *newmem = realloc(body, blen + (size_t)n);
            if (!newmem) {
                free(body);
                return -1;
            }
            body = newmem;
            memcpy(body + blen, tmp, (size_t)n);
            blen += (size_t)n;
        }
    }

    if (!body) {
        /* Nothing to send? just forward headers */
        const char *proxy_header = "X-Proxy: CS112\r\n";
        if (ssl_write_n(ssl_client, status_line, strlen(status_line)) < 0)
            return -1;
        if (ssl_write_n(ssl_client, resp_headers, resp_hlen) < 0)
            return -1;
        if (ssl_write_n(ssl_client, proxy_header, strlen(proxy_header)) < 0)
            return -1;
        if (ssl_write_n(ssl_client, "\r\n", 2) < 0)
            return -1;
        return 0;
    }
    body[blen] = '\0';

    /* Build a reasonable URL string for backend */
    char page_url[2048];
    if (host_header[0] != '\0') {
        snprintf(page_url, sizeof(page_url), "https://%s%s", host_header, path);
    } else {
        snprintf(page_url, sizeof(page_url), "https://unknown%s", path);
    }

    /* -------- Call backend to modify HTML -------- */
    char *enhanced = call_backend_modify_html(body, page_url);
    if (!enhanced) {
        /* fallback: use original body */
        enhanced = malloc(blen + 1);
        if (!enhanced) {
            free(body);
            return -1;
        }
        memcpy(enhanced, body, blen);
        enhanced[blen] = '\0';
    }

    size_t new_len = strlen(enhanced);
    free(body);

    /* -------- Send modified response to client -------- */

    const char *proxy_header = "X-Proxy: CS112\r\n";

    if (ssl_write_n(ssl_client, status_line, strlen(status_line)) < 0)
        goto out_fail;

    /* write original headers (without old Content-Length) */
    if (ssl_write_n(ssl_client, resp_headers, resp_hlen) < 0)
        goto out_fail;

    /* our injected headers */
    char cl_header[64];
    snprintf(cl_header, sizeof(cl_header),
             "Content-Length: %zu\r\n", new_len);

    if (ssl_write_n(ssl_client, proxy_header, strlen(proxy_header)) < 0)
        goto out_fail;
    if (ssl_write_n(ssl_client, cl_header, strlen(cl_header)) < 0)
        goto out_fail;

    /* blank line then body */
    if (ssl_write_n(ssl_client, "\r\n", 2) < 0)
        goto out_fail;
    if (ssl_write_n(ssl_client, enhanced, new_len) < 0)
        goto out_fail;

    free(enhanced);
    return 0;

out_fail:
    free(enhanced);
    return -1;
}

/* ====================== Public entry: CONNECT handler ====================== */

int handle_connect(int client_fd,
                   const char *ca_cert_path,
                   const char *ca_key_path)
{
    char line[4096];
    char host[512] = "";
    char port[16]  = "";

    if (load_ca_material(ca_cert_path, ca_key_path) < 0) {
        const char *resp =
            "HTTP/1.1 500 Internal Server Error\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return -1;
    }

    /* 1) Read the CONNECT request line from the client. */
    ssize_t n = read_line_crlf(client_fd, line, sizeof(line));
    if (n <= 0) {
        const char *resp =
            "HTTP/1.1 400 Bad Request\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return -1;
    }

    if (parse_connect_line(line, host, sizeof(host),
                           port, sizeof(port)) != 0) {
        const char *resp =
            "HTTP/1.1 400 Bad Request\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return -1;
    }

    /* 2) Consume the rest of CONNECT headers until blank line. */
    for (;;) {
        n = read_line_crlf(client_fd, line, sizeof(line));
        if (n <= 0) {
            const char *resp =
                "HTTP/1.1 400 Bad Request\r\n"
                "Content-Length: 0\r\n"
                "Connection: close\r\n\r\n";
            (void)write_n(client_fd, resp, strlen(resp));
            return -1;
        }
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            break;
        }
    }

    /* 3) Connect to upstream server via TCP. */
    int server_fd = connect_tcp(host, port);
    if (server_fd < 0) {
        const char *resp =
            "HTTP/1.1 502 Bad Gateway\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        (void)write_n(client_fd, resp, strlen(resp));
        return -1;
    }

    /* 4) Inform client that the tunnel is ready. */
    const char *ok_resp =
        "HTTP/1.1 200 Connection Established\r\n"
        "Proxy-Agent: CS112-Proxy\r\n\r\n";
    if (write_n(client_fd, ok_resp, strlen(ok_resp)) < 0) {
        close(server_fd);
        return -1;
    }

    /* 5) Set up TLS server side (proxy <-> browser). */

    SSL_CTX *server_ctx = SSL_CTX_new(TLS_server_method());
    if (!server_ctx) {
        close(server_fd);
        return -1;
    }

    X509 *leaf = create_leaf_cert_for_host(host);
    if (!leaf) {
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }

    if (!SSL_CTX_use_certificate(server_ctx, leaf)) {
        X509_free(leaf);
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }
    X509_free(leaf);

    if (!SSL_CTX_use_PrivateKey(server_ctx, g_leaf_pkey)) {
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }

    SSL *ssl_client = SSL_new(server_ctx);
    if (!ssl_client) {
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }
    SSL_set_fd(ssl_client, client_fd);

    if (SSL_accept(ssl_client) <= 0) {
        SSL_free(ssl_client);
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }

    /* 6) Set up TLS client side (proxy <-> origin). */

    SSL *ssl_server = SSL_new(g_client_ctx);
    if (!ssl_server) {
        SSL_free(ssl_client);
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }
    SSL_set_fd(ssl_server, server_fd);

    /* SNI for upstream host */
    SSL_set_tlsext_host_name(ssl_server, host);

    if (SSL_connect(ssl_server) <= 0) {
        SSL_free(ssl_server);
        SSL_free(ssl_client);
        SSL_CTX_free(server_ctx);
        close(server_fd);
        return -1;
    }

    /* 7) MITM exactly one request/response with header injection + LLM. */
    (void)https_mitm_once(ssl_client, ssl_server);

    /* 8) Cleanup TLS and TCP. */
    SSL_shutdown(ssl_client);
    SSL_shutdown(ssl_server);
    SSL_free(ssl_client);
    SSL_free(ssl_server);
    SSL_CTX_free(server_ctx);
    close(server_fd);

    return 0;
}


