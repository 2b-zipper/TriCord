// Minimal HTTPS GET for the notifier: mbedTLS over libctru's sockets, certificate checked against a few
// embedded roots, body handed over in pieces (chunked transfer decoded). Net_Begin/Net_End take and give
// back the socket service and its buffer around a batch of requests, so nothing but the small TLS session
// is held between checks.
#ifndef NOTIFIER_HTTPS_H
#define NOTIFIER_HTTPS_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef void (*HttpBodyFn)(const char *data, size_t length, void *user);

bool Net_Begin(void);
void Net_End(void);
// Wi-Fi connected (ac:u). Checked before a batch: no point in a DNS lookup without it.
bool Net_Online(void);

// GET over one TLS connection that stays open between calls (keep-alive), until Https_Close / Net_End. The TLS
// session is kept across checks: the next connection resumes it instead of a full handshake.
// Returns the HTTP status (0 on a network or TLS failure, or an answer cut short).
int Https_Get(const char *host, const char *path, const char *authorization, HttpBodyFn onBody, void *user);
void Https_Close(void);

#endif
