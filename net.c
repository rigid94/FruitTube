// net.c - HTTP(S) GET on the console (libSceHttp + libSceSsl). From FruitBasket's store app (apps/fruitbasket/net.c).
// A payload has no access to the system's root certificates: every server fails verification with "unknown CA"
// (verify error 0x20; measured). The SSL callback accepts that one error and no other (a wrong name, an expired
// certificate still fail). The connection is encrypted but the server isn't authenticated: downloads are checked
// against the SHA-256 in Packages. (sceHttpsDisableOption hangs; sceHttp2 has the same CA problem.)
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <pthread.h>
#include "net.h"

int sceNetInit(void);
int sceNetPoolCreate(const char *, int, int);
int sceSslInit(size_t);
int sceHttpInit(int, int, size_t);
int sceHttpCreateTemplate(int, const char *, int, int);
int sceHttpCreateConnectionWithURL(int, const char *, bool);
int sceHttpCreateRequestWithURL(int, int, const char *, uint64_t);
int sceHttpSendRequest(int, const void *, size_t);
int sceHttpGetStatusCode(int, int *);
int sceHttpReadData(int, void *, size_t);
int sceHttpDeleteRequest(int);
int sceHttpDeleteConnection(int);
int sceHttpsGetSslError(int, int *, uint32_t *);
int sceHttpsSetSslCallback(int, int (*)(int, unsigned int, void *const *, int, void *), void *);
int sceHttpSetResponseHeaderMaxSize(int, size_t);
int sceHttpAddRequestHeader(int, const char *, const char *, uint32_t);
int sceHttpSetAutoRedirect(int, int);
int sceHttpSetConnectTimeOut(int, uint32_t);
int sceHttpSetRecvTimeOut(int, uint32_t);
int sceHttpGetAllResponseHeaders(int, char **, size_t *);

#define VERIFY_UNKNOWN_CA 0x20
char net_why[96];
static int g_tmpl = -1;
static int ssl_cb(int ssl, unsigned int err, void *const *certs, int n, void *arg) {
    (void)ssl; (void)certs; (void)n; (void)arg;
    if (err & ~VERIFY_UNKNOWN_CA) snprintf(net_why, sizeof net_why, "certificate refused (verify error %x)", err);
    return err & ~VERIFY_UNKNOWN_CA ? -1 : 0;
}
static int net_open(void) {
    if (g_tmpl >= 0) return 0;
    int r = sceNetInit();
    int pool = sceNetPoolCreate("fruittube", 64 * 1024, 0);
    int ssl = pool < 0 ? -1 : sceSslInit(256 * 1024);
    int http = ssl < 0 ? -1 : sceHttpInit(pool, ssl, 256 * 1024);
    g_tmpl = http < 0 ? -1 : sceHttpCreateTemplate(http, "FruitTube/" NET_AGENT, 2, 1);
    if (g_tmpl >= 0) {
        sceHttpsSetSslCallback(g_tmpl, ssl_cb, NULL);
        // the library's default is 5000 bytes of response headers; some Invidious instances send more (two long
        // Content-Security-Policy headers: 5.6 KB measured), which fails the request with 80431073
        sceHttpSetResponseHeaderMaxSize(g_tmpl, 32 * 1024);
    }
    else snprintf(net_why, sizeof net_why, "init: net %x pool %x ssl %x http %x tmpl %x", r, pool, ssl, http, g_tmpl);
    return g_tmpl < 0 ? -1 : 0;
}
static int net_init(void) {   // (a search and a server check can be the first at the same time)
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m); int r = net_open(); pthread_mutex_unlock(&m);
    return r;
}
// A server that is gone must not hold the app up: 8 seconds to connect, `quiet` seconds without a byte.
static void net_limits(int req, unsigned quiet) { sceHttpSetConnectTimeOut(req, 8 * 1000000); sceHttpSetRecvTimeOut(req, quiet * 1000000); }

static int get(const char *url, uint8_t **out, size_t *n, size_t max, volatile uint32_t *got, unsigned quiet) {
    *out = NULL; *n = 0; net_why[0] = 0;
    if (net_init()) return NET_ESETUP;
    int c = sceHttpCreateConnectionWithURL(g_tmpl, url, true); if (c < 0) { snprintf(net_why, sizeof net_why, "connection %x", c); return NET_ESETUP; }
    int req = sceHttpCreateRequestWithURL(c, 0 /* GET */, url, 0);
    if (req < 0) { snprintf(net_why, sizeof net_why, "request %x", req); sceHttpDeleteConnection(c); return NET_ESETUP; }
    net_limits(req, quiet);
    int status = 0, r = NET_ECONNECT, e = sceHttpSendRequest(req, NULL, 0);
    if (e) { int en = 0; uint32_t det = 0; sceHttpsGetSslError(req, &en, &det); if (!net_why[0]) snprintf(net_why, sizeof net_why, "send %x (ssl %x %x)", e, en, det); }
    else if ((e = sceHttpGetStatusCode(req, &status))) snprintf(net_why, sizeof net_why, "status %x", e);
    else if (status != 200) r = status;
    else {
        size_t cap = 64 * 1024, len = 0; uint8_t *b = malloc(cap); r = b ? 0 : NET_ETOOBIG;
        for (int k; !r && (k = sceHttpReadData(req, b + len, cap - len)) != 0; ) {
            if (k < 0) { snprintf(net_why, sizeof net_why, "read %x", k); r = NET_ECONNECT; break; }
            len += (size_t)k; if (got) *got = (uint32_t)len;
            if (len == cap) { if (cap >= max) { r = NET_ETOOBIG; break; } cap *= 2; uint8_t *nb = realloc(b, cap); if (!nb) r = NET_ETOOBIG; else b = nb; }
        }
        if (r) free(b); else { *out = b; *n = len; }
    }
    sceHttpDeleteRequest(req); sceHttpDeleteConnection(c);
    return r;
}
int net_get(const char *url, uint8_t **out, size_t *n, size_t max, volatile uint32_t *got) { return get(url, out, n, max, got, 30); }
int net_ask(const char *url, uint8_t **out, size_t *n, size_t max) { return get(url, out, n, max, NULL, 12); }

// Bytes off .. off + len - 1 of url into out (a Range request; redirects are followed). Returns how many came
// (fewer at the end of the file), or < 0: NET_E*, or minus the HTTP status when it is neither 206 nor 200.
int net_get_range(const char *url, int64_t off, int len, uint8_t *out) {
    net_why[0] = 0;
    if (net_init()) return NET_ESETUP;
    if (len <= 0 || off < 0) return NET_ESETUP;
    int c = sceHttpCreateConnectionWithURL(g_tmpl, url, true); if (c < 0) { snprintf(net_why, sizeof net_why, "connection %x", c); return NET_ESETUP; }
    int req = sceHttpCreateRequestWithURL(c, 0 /* GET */, url, 0);
    if (req < 0) { snprintf(net_why, sizeof net_why, "request %x", req); sceHttpDeleteConnection(c); return NET_ESETUP; }
    net_limits(req, 30);
    char range[80]; snprintf(range, sizeof range, "bytes=%lld-%lld", (long long)off, (long long)(off + len - 1));
    int status = 0, r = NET_ECONNECT, e = sceHttpAddRequestHeader(req, "Range", range, 0 /* replace */);
    if (e) snprintf(net_why, sizeof net_why, "range header %x", e);
    else if ((e = sceHttpSendRequest(req, NULL, 0))) { int en = 0; uint32_t det = 0; sceHttpsGetSslError(req, &en, &det); if (!net_why[0]) snprintf(net_why, sizeof net_why, "send %x (ssl %x %x)", e, en, det); }
    else if ((e = sceHttpGetStatusCode(req, &status))) snprintf(net_why, sizeof net_why, "status %x", e);
    else if (status != 206 && (status != 200 || off)) { snprintf(net_why, sizeof net_why, "HTTP %d for a range", status); r = status > 0 ? -status : NET_ECONNECT; }
    else {
        int got = 0;
        for (int k; got < len && (k = sceHttpReadData(req, out + got, (size_t)(len - got))) != 0; ) {
            if (k < 0) { snprintf(net_why, sizeof net_why, "read %x", k); got = -1; break; }
            got += k;
        }
        r = got > 0 ? got : NET_ECONNECT;
    }
    sceHttpDeleteRequest(req); sceHttpDeleteConnection(c);
    return r;
}

// One header's value out of a block of response headers (name with its colon, e.g. "location:"). 0: found.
static int header_value(const char *h, size_t hn, const char *name, char *out, size_t cap) {
    size_t nn = strlen(name);
    for (size_t i = 0; i + nn < hn; i++) {
        if ((i && h[i - 1] != '\n') || strncasecmp(h + i, name, nn)) continue;
        size_t a = i + nn, b; while (a < hn && (h[a] == ' ' || h[a] == '\t')) a++;
        for (b = a; b < hn && h[b] != '\r' && h[b] != '\n'; b++) ;
        if (b - a >= cap) return -1;
        memcpy(out, h + a, b - a); out[b - a] = 0; return 0;
    }
    return -1;
}
// Where url leads: asks for its first byte and follows the redirects itself (up to 6), so the address that finally
// answers is known. That address goes to out (cap bytes), the file's whole size to *total (-1: not said). Returns 0,
// or < 0: NET_E*, or minus the HTTP status that ended it.
int net_resolve(const char *url, char *out, size_t cap, long long *total) {
    net_why[0] = 0; if (total) *total = -1;
    if (net_init()) return NET_ESETUP;
    if (snprintf(out, cap, "%s", url) >= (int)cap) return NET_ESETUP;
    char *next = malloc(cap); if (!next) return NET_ESETUP;
    int r = NET_ECONNECT;
    for (int hop = 0; hop < 7; hop++) {
        int c = sceHttpCreateConnectionWithURL(g_tmpl, out, true); if (c < 0) { snprintf(net_why, sizeof net_why, "connection %x", c); r = NET_ESETUP; break; }
        int req = sceHttpCreateRequestWithURL(c, 0 /* GET */, out, 0);
        if (req < 0) { snprintf(net_why, sizeof net_why, "request %x", req); sceHttpDeleteConnection(c); r = NET_ESETUP; break; }
        net_limits(req, 12);
        int status = 0, more = 0, e = sceHttpSetAutoRedirect(req, 0);
        char *h = NULL; size_t hn = 0;
        if (!e) e = sceHttpAddRequestHeader(req, "Range", "bytes=0-0", 0);
        if (e) snprintf(net_why, sizeof net_why, "request setup %x", e);
        else if ((e = sceHttpSendRequest(req, NULL, 0))) { int en = 0; uint32_t det = 0; sceHttpsGetSslError(req, &en, &det); if (!net_why[0]) snprintf(net_why, sizeof net_why, "send %x (ssl %x %x)", e, en, det); }
        else if ((e = sceHttpGetStatusCode(req, &status))) snprintf(net_why, sizeof net_why, "status %x", e);
        else if (status == 200 || status == 206) {
            char cr[96];
            if (total && !sceHttpGetAllResponseHeaders(req, &h, &hn) && h && !header_value(h, hn, "content-range:", cr, sizeof cr)) { const char *sl = strchr(cr, '/'); if (sl && sl[1] >= '0' && sl[1] <= '9') *total = atoll(sl + 1); }
            r = 0;
        }
        else if (status >= 301 && status <= 308 && hop < 6) {
            if (!sceHttpGetAllResponseHeaders(req, &h, &hn) && h && !header_value(h, hn, "location:", next, cap)) {
                if (!strncmp(next, "http://", 7) || !strncmp(next, "https://", 8)) more = 1;
                else if (next[0] == '/') {   // the same server: its origin + this path
                    const char *o = strstr(out, "://"), *sl = o ? strchr(o + 3, '/') : NULL; size_t on = sl ? (size_t)(sl - out) : strlen(out), pn = strlen(next);
                    if (on + pn < cap) { memmove(next + on, next, pn + 1); memcpy(next, out, on); more = 1; }
                }
            }
            if (!more) snprintf(net_why, sizeof net_why, "HTTP %d without a usable Location", status);
        }
        else { snprintf(net_why, sizeof net_why, "HTTP %d", status); r = status > 0 ? -status : NET_ECONNECT; }
        sceHttpDeleteRequest(req); sceHttpDeleteConnection(c);
        if (!more) break;
        memcpy(out, next, cap);
    }
    free(next);
    return r;
}
