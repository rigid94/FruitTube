// FruitTube: the servers (Invidious instances) the app can ask, and in which order. Kept apart from the phone and the
// network so it can be tested on a PC: test_parse.c, `make test`.
// A server can be good for one thing and not another (many public ones answer searches but serve no video to apps), so
// what happened is remembered per kind of request. Nothing is ever struck off: one that failed goes to the back of
// the line for ten minutes.
#pragma once
#include <ctype.h>
#include "parse.h"

#define MAX_SERVERS 12
#define SERVER_LEN 128
#define SERVER_REST 600      // seconds a server that failed stays behind the others
enum { SK_SEARCH, SK_TREND, SK_VIDEO, SK_KINDS };
enum { SV_OWN, SV_BUILTIN, SV_FOUND };      // typed by the player, in the app, from the public directory
struct server { char url[SERVER_LEN]; int from; struct { int ok; long at; } use[SK_KINDS]; };   // ok: 0 not known, 1 it answered, -1 it didn't

// The servers in the app, best first. Asked on 2026-12-26: all four answer searches and Trending, only the first
// serves video to apps.
static const char *const SERVERS_BUILTIN[] = {
#ifdef SERVERS_TEST_FIRST
    SERVERS_TEST_FIRST,   // (make live-dead)
#endif
    "https://yt.chocolatemoo53.com", "https://invidious.ducks.party", "https://invidious.materialio.us", "https://invidious.f5.si"};
#define SERVERS_DIRECTORY "https://api.invidious.io/instances.json?sort_by=type,users"

static const char *server_host(const char *url) { const char *h = strstr(url, "://"); return h ? h + 3 : url; }

// What someone typed (or pasted) as a server's address, as scheme://host[:port]. Without a scheme: http for an address
// on the home network, https for the rest. 0: written to out; -1: not an address.
static int server_address(const char *in, char *out, size_t cap) {
    while (isspace((unsigned char)*in)) in++;
    const char *scheme = NULL, *h = in;
    if (!strncasecmp(in, "https://", 8)) { scheme = "https://"; h = in + 8; }
    else if (!strncasecmp(in, "http://", 7)) { scheme = "http://"; h = in + 7; }
    size_t n = strcspn(h, "/?# \t\r\n"), host = 0; int dots = 0, digits = 1;
    if (!n || n > 100) return -1;
    if (h[n] && isspace((unsigned char)h[n])) for (const char *p = h + n; *p; p++) if (!isspace((unsigned char)*p)) return -1;   // (more words: not an address)
    while (host < n && h[host] != ':') {
        unsigned char c = (unsigned char)h[host];
        if (!isalnum(c) && c != '-' && c != '.' && c != '_') return -1;
        if (c == '.') { if (!host || h[host - 1] == '.') return -1; dots++; } else if (!isdigit(c)) digits = 0;
        host++;
    }
    if (!host || h[host - 1] == '.') return -1;
    if (host < n) { size_t d = strspn(h + host + 1, "0123456789"); int port = atoi(h + host + 1); if (!d || d > 5 || host + 1 + d != n || port < 1 || port > 65535) return -1; }
    if (!dots && !(host == 9 && !strncasecmp(h, "localhost", 9)) && host == n) return -1;   // ("youtube": a search typed in the wrong place)
    int home = (digits && dots == 3) || !dots || (host > 6 && !strncasecmp(h + host - 6, ".local", 6)) || (host > 4 && !strncasecmp(h + host - 4, ".lan", 4));
    if (!scheme) scheme = home ? "http://" : "https://";
    if (snprintf(out, cap, "%s%.*s", scheme, (int)n, h) >= (int)cap) return -1;
    for (char *p = out; *p; p++) *p = (char)tolower((unsigned char)*p);
    return 0;
}

static int servers_find(const struct server *s, int n, const char *url) { for (int i = 0; i < n; i++) if (!strcmp(s[i].url, url)) return i; return -1; }
// Add url (the player's own goes first). Returns its place, or -1: no room.
static int servers_add(struct server *s, int *n, const char *url, int from) {
    int i = servers_find(s, *n, url); if (i >= 0) return i;
    if (*n >= MAX_SERVERS) { if (from != SV_OWN) return -1; --*n; }   // (the player's own always fits: the last found one makes room)
    i = from == SV_OWN ? 0 : *n;
    memmove(s + i + 1, s + i, sizeof *s * (size_t)(*n - i)); ++*n;
    memset(&s[i], 0, sizeof s[i]); snprintf(s[i].url, sizeof s[i].url, "%s", url); s[i].from = from;
    return i;
}
static void servers_remove(struct server *s, int *n, int i) { if (i < 0 || i >= *n) return; memmove(s + i, s + i + 1, sizeof *s * (size_t)(*n - i - 1)); --*n; }
static void servers_mark(struct server *s, int n, const char *url, int kind, int ok, long now) {
    int i = servers_find(s, n, url); if (i >= 0) { s[i].use[kind].ok = ok; s[i].use[kind].at = now; }
}
// Which servers to ask for this kind of request, in order. choice: the one the player picked ("": automatic). A picked
// server is the only one asked: what is searched for goes nowhere the player didn't choose.
static int servers_order(const struct server *s, int n, const char *choice, int kind, long now, int *out) {
    int k = 0;
    if (choice[0]) { int i = servers_find(s, n, choice); if (i >= 0) out[k++] = i; return k; }
    for (int late = 0; late < 2; late++)
        for (int i = 0; i < n; i++) if ((s[i].use[kind].ok < 0 && now - s[i].use[kind].at < SERVER_REST) == late) out[k++] = i;
    return k;
}
static const char *server_note(const struct server *s) {
    int list = s->use[SK_SEARCH].ok ? s->use[SK_SEARCH].ok : s->use[SK_TREND].ok, video = s->use[SK_VIDEO].ok;
    if (video > 0) return list < 0 ? "Plays videos, no search" : "Plays videos";
    if (list > 0) return video < 0 ? "Search only, no videos" : "Answers searches";
    return list < 0 && video < 0 ? "Not answering" : list < 0 ? "No search" : video < 0 ? "No videos" : "Not checked yet";
}

// The public directory (api.invidious.io): the https servers that say apps may use them. Returns how many, -1: not it.
static int parse_directory(const char *j, char out[][SERVER_LEN], int max) {   // [["host", {"api": true, "type": "https", "uri": "https://host", ...}], ...]
    while (js_space(*j)) j++;
    if (*j != '[') return -1;
    int n = 0;
    for (const char *p = j + 1; n < max; ) {
        while (*p && *p != '[' && *p != ']') p++;
        if (*p != '[') break;
        const char *e = json_skip(p), *o = p + 1; if (!e) break;
        while (o < e && js_space(*o)) o++;
        if (*o == '"') for (o++; o < e && *o != '"'; o++) if (*o == '\\') o++;   // (the name before the object)
        while (o < e && *o != '{') o++;
        const char *oe = o < e ? json_skip(o) : NULL;
        if (oe) {
            char type[16] = "", uri[256] = ""; const char *api = json_key(o, oe, "api");
            json_string(type, sizeof type, json_key(o, oe, "type")); json_string(uri, sizeof uri, json_key(o, oe, "uri"));
            if (api && !strncmp(api, "true", 4) && !strcmp(type, "https") && !strncmp(uri, "https://", 8) && !server_address(uri, out[n], SERVER_LEN)) n++;
        }
        p = e;
    }
    return n;
}

// A server that wasn't told its own name gives addresses without one ("/videoplayback?..."): put it in front. 0: done.
static int absolute_url(const char *base, char *url, size_t cap) {
    if (url[0] != '/') return 0;
    size_t b = strlen(base), n = strlen(url); if (b + n >= cap) { url[0] = 0; return -1; }
    memmove(url + b, url, n + 1); memcpy(url, base, b); return 0;
}
