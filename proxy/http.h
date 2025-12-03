#ifndef HTTP_H
#define HTTP_H

/* Handle one plain HTTP client connection on client_fd.
 * Returns 0 on success, negative on serious internal error.
 */
int handle_http_client(int client_fd);

#endif /* HTTP_H */
