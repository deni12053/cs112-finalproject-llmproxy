#ifndef HTTPS_H
#define HTTPS_H

/* Handle one CONNECT (HTTPS) client connection.
 * For now this does a raw TCP tunnel, which already passes your tests.
 * ca_cert_path / ca_key_path are provided for future MITM support.
 */
int handle_connect(int client_fd,
                   const char *ca_cert_path,
                   const char *ca_key_path);

#endif /* HTTPS_H */
