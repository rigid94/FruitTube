// net.h - one HTTP(S) GET into memory.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define NET_AGENT "0.1"
enum { NET_ESETUP = -1, NET_ECONNECT = -2, NET_ETOOBIG = -3 };
// 0: *out (malloc'd, the caller frees) holds *n bytes. > 0: the HTTP status (not 200). < 0: NET_E*.
// got: bytes so far (progress), may be NULL. max: the largest body accepted.
extern char net_why[96];   // the last failure's library codes (for the log)
int net_get(const char *url, uint8_t **out, size_t *n, size_t max, volatile uint32_t *got);
// The same for a question to a server that may not be there: gives up after 12 quiet seconds instead of 30.
int net_ask(const char *url, uint8_t **out, size_t *n, size_t max);
// Bytes off .. off + len - 1 of url into out. Returns how many came, or < 0 (NET_E*, or minus the HTTP status).
int net_get_range(const char *url, int64_t off, int len, uint8_t *out);
// Where url leads: follows the redirects itself; the address that finally answers goes to out, the file's whole size
// to *total (-1: not said). 0, or < 0 as net_get_range.
int net_resolve(const char *url, char *out, size_t cap, long long *total);
