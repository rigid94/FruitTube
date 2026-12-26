// FruitTube: reading the two JSON answers (Invidious video lists, SponsorBlock segments). Kept apart from the phone
// so it can be tested on a PC: test_parse.c, `make test`.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_RESULTS 20
#define MAX_SEGS 24
struct video { char id[24], title[256], author[96]; int seconds, live; };

static int js_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// The byte after the object or array that starts at p; NULL when the text ends first.
static const char *json_skip(const char *p) {
    int depth = 0, in = 0;
    for (; *p; p++) {
        if (in) { if (*p == '\\' && p[1]) p++; else if (*p == '"') in = 0; }
        else if (*p == '"') in = 1;
        else if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') { if (--depth <= 0) return depth ? NULL : p + 1; }
    }
    return NULL;
}

// The value of `key` in the object a..b, the object's own keys only (not those of what it holds); NULL: none.
static const char *json_key(const char *a, const char *b, const char *key) {
    int depth = 0; size_t kl = strlen(key);
    for (const char *p = a; p < b; p++) {
        if (*p == '"') {
            const char *s = p + 1, *e = s;
            while (e < b && *e != '"') e += (*e == '\\' && e + 1 < b) ? 2 : 1;
            if (e >= b) return NULL;
            const char *v = e + 1; while (v < b && js_space(*v)) v++;
            if (depth == 1 && v < b && *v == ':' && (size_t)(e - s) == kl && !memcmp(s, key, kl)) {
                for (v++; v < b && js_space(*v); v++) {}
                return v < b ? v : NULL;
            }
            p = e;
        } else if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') depth--;
    }
    return NULL;
}

static int js_hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i]; int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}
static size_t js_utf8(char *o, unsigned cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) { o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 63)); o[2] = (char)(0x80 | (cp & 63)); return 3; }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 63)); o[2] = (char)(0x80 | (cp >> 6 & 63)); o[3] = (char)(0x80 | (cp & 63)); return 4;
}

// The JSON string at p (its opening quote) as UTF-8 in out, cut at a whole character; line breaks become spaces.
static void json_string(char *out, size_t cap, const char *p) {
    size_t n = 0; out[0] = 0;
    if (!p || *p != '"' || cap < 5) return;
    for (p++; *p && *p != '"' && n + 5 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\\' && p[1]) {
            p++;
            if (*p == 'u') {
                int u = js_hex4(p + 1); if (u < 0) break;
                p += 4; unsigned cp = (unsigned)u;
                if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') {   // a surrogate pair
                    int lo = js_hex4(p + 3);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + ((unsigned)lo - 0xDC00); p += 6; }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = '?';
                if (cp < 0x20) cp = ' ';
                n += js_utf8(out + n, cp);
            } else out[n++] = (*p == 'n' || *p == 'r' || *p == 't' || *p == 'b' || *p == 'f') ? ' ' : *p;
        } else if (c < 0x20) out[n++] = ' ';
        else if (c < 0x80) out[n++] = (char)c;
        else {   // a UTF-8 sequence, copied whole
            int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1, ok = len > 1;
            for (int i = 1; i < len && ok; i++) ok = ((unsigned char)p[i] & 0xC0) == 0x80;
            if (!ok) { out[n++] = '?'; continue; }
            memcpy(out + n, p, (size_t)len); n += (size_t)len; p += len - 1;
        }
    }
    out[n] = 0;
}

// An Invidious list of videos (search, trending). Returns how many were read into v, or -1: the text isn't a JSON array
// (e.g. a web page from a proxy that wants a browser).
static int parse_results(const char *j, struct video *v, int max) {
    while (js_space(*j)) j++;
    if (*j != '[') return -1;
    int n = 0;
    for (const char *p = j + 1; n < max; ) {
        while (*p && *p != '{' && *p != ']') p++;
        if (*p != '{') break;
        const char *e = json_skip(p); if (!e) break;
        struct video *x = &v[n]; memset(x, 0, sizeof *x);
        json_string(x->id, sizeof x->id, json_key(p, e, "videoId"));
        json_string(x->title, sizeof x->title, json_key(p, e, "title"));
        json_string(x->author, sizeof x->author, json_key(p, e, "author"));
        const char *len = json_key(p, e, "lengthSeconds"); x->seconds = len ? atoi(len) : 0;
        const char *live = json_key(p, e, "liveNow"); x->live = live && !strncmp(live, "true", 4);
        if (x->seconds < 0 || x->seconds > 2000000) x->seconds = 0;
        size_t idl = strlen(x->id);
        if (idl >= 6 && idl <= 12 && strspn(x->id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == idl && x->title[0]) n++;
        p = e;
    }
    return n;
}

// SponsorBlock's skipSegments answer: the "skip" segments in order of their start, in whole seconds. Returns how many.
static int parse_segments(const char *j, int *start, int *end, int max) {
    while (js_space(*j)) j++;
    if (*j != '[') return 0;
    int n = 0;
    for (const char *p = j + 1; n < max; ) {
        while (*p && *p != '{' && *p != ']') p++;
        if (*p != '{') break;
        const char *e = json_skip(p); if (!e) break;
        const char *seg = json_key(p, e, "segment"), *act = json_key(p, e, "actionType");
        double a = 0, b = 0; char kind[16] = "skip";
        if (act) json_string(kind, sizeof kind, act);
        if (seg && !strcmp(kind, "skip") && sscanf(seg, "[ %lf , %lf", &a, &b) == 2 && a >= 0 && b > a && b < 2000000) {
            int i = n++;
            for (; i > 0 && start[i - 1] > (int)a; i--) { start[i] = start[i - 1]; end[i] = end[i - 1]; }
            start[i] = (int)a; end[i] = (int)(b + 0.999);
        }
        p = e;
    }
    return n;
}

// ---- a video's streams (Invidious /api/v1/videos/<id>?local=true)
#define URL_MAX 4096
struct streams { char video[URL_MAX], audio[URL_MAX], hls[URL_MAX]; long long video_bytes, audio_bytes; int seconds, live, video_itag, audio_itag; };   // hls: a live video's playlist address ("": none)

static long long json_number(const char *v) {   // a number, or a number inside quotes ("clen":"454007")
    if (!v) return 0;
    if (*v == '"') v++;
    return atoll(v);
}
// The picture and sound the player can decode: H.264 in MP4 at 240p (else 144p, else 360p), AAC in MP4 (the video's
// original language when it has dubbed ones). Returns 0, -1: not a video's JSON, -2: live (no fixed streams),
// -3: no picture stream it can play.
static int parse_streams(const char *j, struct streams *s) {
    static const int VIDEO[] = {133, 160, 134}, AUDIO[] = {140, 139};
    memset(s, 0, sizeof *s);
    while (js_space(*j)) j++;
    if (*j != '{') return -1;
    const char *end = json_skip(j); if (!end) return -1;
    s->seconds = (int)json_number(json_key(j, end, "lengthSeconds"));
    const char *live = json_key(j, end, "liveNow"); s->live = live && !strncmp(live, "true", 4);
    const char *hls = json_key(j, end, "hlsUrl"); if (hls && *hls == '"') json_string(s->hls, sizeof s->hls, hls);
    const char *arr = json_key(j, end, "adaptiveFormats");
    if (!arr || *arr != '[') return s->live ? -2 : -1;
    int vrank = 99, arank = 99, aorig = 0;
    for (const char *p = arr + 1; ; ) {
        while (*p && *p != '{' && *p != ']') p++;
        if (*p != '{') break;
        const char *e = json_skip(p); if (!e) break;
        int itag = (int)json_number(json_key(p, e, "itag")); const char *url = json_key(p, e, "url");
        for (int i = 0; url && i < 3; i++) if (itag == VIDEO[i] && i < vrank) {
            json_string(s->video, sizeof s->video, url); s->video_bytes = json_number(json_key(p, e, "clen"));
            if (s->video[0] && s->video_bytes > 0) { vrank = i; s->video_itag = itag; }
        }
        for (int i = 0; url && i < 2; i++) if (itag == AUDIO[i]) {
            char u[URL_MAX]; json_string(u, sizeof u, url);
            int orig = strstr(u, "acont%3Doriginal") != NULL || strstr(u, "acont=original") != NULL; long long n = json_number(json_key(p, e, "clen"));
            // the original language beats a dubbed one; among equals the better format, and the first one listed
            if (u[0] && n > 0 && (orig > aorig || (orig == aorig && i < arank))) { memcpy(s->audio, u, sizeof u); s->audio_bytes = n; arank = i; aorig = orig; s->audio_itag = itag; }
        }
        p = e;
    }
    if (vrank == 99) { s->video[0] = 0; return s->live ? -2 : -3; }
    if (arank == 99) { s->audio[0] = 0; s->audio_bytes = 0; }
    return 0;
}

// ---- a live video's HLS playlists (the proxy's hlsUrl with local=true, then the two playlists it names)
struct hls { char video[URL_MAX], audio[URL_MAX]; int height; };
// One attribute of a playlist tag line (RESOLUTION=426x240, AUDIO="234"): its value without quotes. 0: found.
static int m3u_attr(const char *line, const char *eol, const char *name, char *out, size_t cap) {
    size_t nn = strlen(name);
    for (const char *p = line; p + nn < eol; p++) {
        if (strncmp(p, name, nn) || p[nn] != '=' || (p > line && p[-1] != ',' && p[-1] != ':')) continue;
        const char *a = p + nn + 1, *b;
        if (*a == '"') { a++; for (b = a; b < eol && *b != '"'; b++) ; } else for (b = a; b < eol && *b != ','; b++) ;
        if ((size_t)(b - a) >= cap) return -1;
        memcpy(out, a, (size_t)(b - a)); out[b - a] = 0; return 0;
    }
    return -1;
}
static int m3u_url(const char *p) { return !strncmp(p, "http", 4) || (p[0] == '/' && p[1] != '/'); }   // ('/': on the same server, see absolute_url)
static const char *m3u_eol(const char *p) { while (*p && *p != '\n' && *p != '\r') p++; return p; }
static const char *m3u_next(const char *p) { p = m3u_eol(p); while (*p == '\n' || *p == '\r') p++; return p; }
// The master playlist: the H.264 picture nearest 240 lines (with the better sound when there are two of that size)
// and the sound playlist it names. Returns 0, -1: not a playlist, -3: nothing in it this player can use.
static int parse_hls_master(const char *m, struct hls *h) {
    memset(h, 0, sizeof *h);
    if (strncmp(m, "#EXTM3U", 7)) return -1;
    char group[64] = "", v[64]; long best = -1, best_bw = -1;
    for (const char *p = m; *p; p = m3u_next(p)) {
        const char *e = m3u_eol(p);
        if (strncmp(p, "#EXT-X-STREAM-INF:", 18)) continue;
        const char *u = m3u_next(p), *ue = m3u_eol(u);
        if (!m3u_url(u) || (size_t)(ue - u) >= sizeof h->video) continue;
        if (!m3u_attr(p, e, "CODECS", v, sizeof v) && !strstr(v, "avc1")) continue;
        int height = 0; if (!m3u_attr(p, e, "RESOLUTION", v, sizeof v)) { const char *x = strchr(v, 'x'); if (x) height = atoi(x + 1); }
        long bw = m3u_attr(p, e, "BANDWIDTH", v, sizeof v) ? 0 : atol(v);
        long off = height > 240 ? (height - 240) * 2 : 240 - height;   // (144 lines rather than 360: the phone's picture is 256 wide)
        if (!height) off = 100000;
        if (best >= 0 && (off > best || (off == best && bw <= best_bw))) continue;
        best = off; best_bw = bw; h->height = height;
        memcpy(h->video, u, (size_t)(ue - u)); h->video[ue - u] = 0;
        if (m3u_attr(p, e, "AUDIO", group, sizeof group)) group[0] = 0;
    }
    if (best < 0) return -3;
    for (const char *p = m; group[0] && *p; p = m3u_next(p)) {
        const char *e = m3u_eol(p); char g[64], type[16];
        if (strncmp(p, "#EXT-X-MEDIA:", 13) || m3u_attr(p, e, "TYPE", type, sizeof type) || strcmp(type, "AUDIO")) continue;
        if (m3u_attr(p, e, "GROUP-ID", g, sizeof g) || strcmp(g, group)) continue;
        if (!m3u_attr(p, e, "URI", h->audio, sizeof h->audio) && m3u_url(h->audio)) break;
        h->audio[0] = 0;
    }
    return 0;
}
// Where a segment address holds its number ("sq=123" in the query, or "/sq/123/" in the path). 0: found.
static int find_sq(const char *url, int *at, int *len) {
    for (const char *p = url; (p = strstr(p, "sq")) != NULL; p += 2) {
        if (p == url || (p[2] != '=' && p[2] != '/')) continue;
        if (p[2] == '=' ? (p[-1] != '?' && p[-1] != '&') : p[-1] != '/') continue;
        const char *d = p + 3; int n = 0; while (d[n] >= '0' && d[n] <= '9') n++;
        if (n) { *at = (int)(d - url); *len = n; return 0; }
    }
    return -1;
}
// A media playlist: its last segment's address and number, and whether the broadcast has ended.
// Returns 0, -1: not a playlist, -3: no segment it can follow.
struct hls_tail { char url[URL_MAX]; long long sq; int ended; };
static int parse_hls_media(const char *m, struct hls_tail *t) {
    memset(t, 0, sizeof *t);
    if (strncmp(m, "#EXTM3U", 7)) return -1;
    const char *last = NULL, *last_e = NULL;
    for (const char *p = m; *p; p = m3u_next(p)) {
        if (!strncmp(p, "#EXT-X-ENDLIST", 14)) t->ended = 1;
        if (m3u_url(p)) { last = p; last_e = m3u_eol(p); }
    }
    if (!last || (size_t)(last_e - last) >= sizeof t->url) return -3;
    memcpy(t->url, last, (size_t)(last_e - last)); t->url[last_e - last] = 0;
    int at, len; if (find_sq(t->url, &at, &len)) return -3;
    t->sq = atoll(t->url + at);
    return 0;
}
// The address of segment number sq, from any segment's address of the same stream. 0: written to out.
static int segment_url(const char *any, long long sq, char *out, size_t cap) {
    int at, len; if (find_sq(any, &at, &len)) return -1;
    return snprintf(out, cap, "%.*s%lld%s", at, any, sq, any + at + len) < (int)cap ? 0 : -1;
}
