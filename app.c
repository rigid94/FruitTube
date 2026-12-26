// FruitTube: anonymous search through an Invidious instance's API, and playback on the phone's own screen: the
// instance's 240p H.264 + AAC streams are fetched in pieces, decoded here (video/player.c, FFmpeg) and shown as the
// Video page's live picture with the sound through FruitBasket's app audio. SponsorBlock's marked segments are skipped
// as they come up. Live broadcasts play from the instance's HLS playlists: 5-second pieces, about 15 seconds behind.
// Texts: 0 status (Browse), 1 the picked video's title, 2 its channel, 3 the volume, 4 a line about the video (SponsorBlock, errors),
//        5 Playing / Paused / Loading, 6 where playback is, 7 On / Off (skipping), 8 the server in use (Automatic, or its
//        name), 9 how a server check is going. On the Server page, 4 is that page's own line.
// The servers (servers.h): the ones in the app, the player's own and the public directory's. Automatic asks them in
// order until one answers, apart for searches, Trending and videos; a server the player picked is the only one asked.
// The first line of <app folder>/proxy.txt still works: a new address there becomes the player's own server, picked.
// Test triggers (empty files in the app folder): "probe" searches for "test", "probetrend" loads Trending,
// "probeplay" plays the first result for 20 seconds without the phone (decoding and timing only: the log says how it
// went), "probeskip" does the same with a video that has marked sections, from just before the first one, and
// "probestale" is probeskip with the stream address spoiled once it plays, so the next read is refused (the app must
// ask for new addresses and go on). The log never holds what was typed. "probelive" searches for a live broadcast and plays the first for 45 seconds, unseen.
#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "phone.h"
#include "proto.h"
#include "app_gen.h"
#include "net.h"
#include "parse.h"
#include "servers.h"
#include "video/player.h"

#define SB "https://sponsor.ajay.app"
#define SB_CATS "%5B%22sponsor%22,%22selfpromo%22,%22interaction%22,%22intro%22,%22outro%22%5D"
#define PAGE_VIDEO 1
#define PAGE_SERVER 2
#define LEAD 960            // sound kept ahead of the clock, in frames (20 ms)
#define SEEK_STEP 10

enum { JOB_SEARCH = SK_SEARCH, JOB_TREND = SK_TREND, JOB_PLAY = SK_VIDEO };   // (a job's kind is what it asks a server for)
// A stream: the address the proxy's API gave (api), and the address that finally answers for it (url, once pinned).
// The proxy has several backends; a stream address works on the one that issued it, and a backend can start refusing
// a video part-way (403). So redirects are followed once and the result kept, and when a backend refuses, the stream
// moves to another one: the proxy's latest_version address picks a backend anew at each request.
struct netsrc { struct playback *pb; char api[URL_MAX], url[URL_MAX]; const char *what; long long size; int itag, pinned; long fails, reads; };
// A live stream: pieces numbered in order. url: the address of any one of them (on the backend that answers), sq: the
// next to fetch, seg: the one being handed to the player.
struct livesrc { char url[URL_MAX]; const char *what; long long sq; uint8_t *seg; size_t len, pos; int empty, fails; long got; };
struct playback { player *p; struct netsrc v, a; struct livesrc lv, la; char id[24], proxy[SERVER_LEN], refused[100]; int seconds, refreshes, live, marked; volatile int spoil; time_t refused_at; };
struct job { int kind; char path[1000], id[24]; int seconds; struct playback *old; };

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;   // everything below, between the workers and the phone's thread
static struct video videos[MAX_RESULTS];
static int count, selected = -1, busy, dirty = 1, list_gen;
static int seg_start[MAX_SEGS], seg_end[MAX_SEGS], nseg;
static char status[220] = "Search YouTube without signing in.", detail[220] = " ";
static struct server servers[MAX_SERVERS]; static int nservers;
static char choice[SERVER_LEN];      // the server the player picked ("": automatic)
static char check_text[48] = " ", server_line[220] = " ";
static int checking, checked, cancel_play; static time_t directory_at;
static struct playback *pb;          // the video that is open (NULL: none)
// the phone's thread only
static int want_play = 1, autoskip = 1, audio_h = -1, headless, skipped, start_at, started, said_live, spoil_pending, live_retries, live_probe;
static double live_retry_t;
static int cur_page, list_top, text_for_server, pick_next = -1;   // list_top: put the list's selector on this row + 1 when it is painted next
static int volume = 100;            // 0..100 in steps of 10 (kept: the "volume" preference)
// The phone going away (a call, a cutscene, put away) and coming back: the host opens the app on its first page again.
// A video that was open stays open, and the app goes back to its page (restore: until the host shows it).
static int restore, restore_tries; static double tick_now, shown_t = -100, restore_t;
static double pace_t, headless_until, log_t; static long pace_frames, shown_pictures, stalls;
static uint8_t frame[BC7_BYTES]; static int16_t pcm[512 * 2];

#define AUTO_LINE "Automatic asks the servers below in turn and moves on when one doesn't answer. Pick one to use only that one."
#define PICK_LINE "Only the picked server is asked. Pick Automatic to let FruitTube move on when a server doesn't answer."

// ---- the servers (mu is held for the ones marked so)
static int own_index(void) { for (int i = 0; i < nservers; i++) if (servers[i].from == SV_OWN) return i; return -1; }   // mu
static void choose(const char *url) {   // mu. "": automatic
    snprintf(choice, sizeof choice, "%s", url); phone_pref_set_text("server", choice);
    snprintf(server_line, sizeof server_line, "%s", choice[0] ? PICK_LINE : AUTO_LINE); dirty = 1;
    phone_log("server: %s", choice[0] ? choice : "automatic");
}
static void set_own(const char *url) {   // mu. The player's own server, picked at once; "": none
    int i = own_index();
    if (i >= 0) { int was = !strcmp(choice, servers[i].url); servers_remove(servers, &nservers, i); if (was) choose(""); }
    if (url[0]) { servers_add(servers, &nservers, url, SV_OWN); choose(url); }
    i = own_index(); phone_pref_set_text("own_server", i >= 0 ? servers[i].url : ""); dirty = 1;
}
static void read_proxy_file(void) {   // mu. (an address that was there before doesn't undo what was picked on the phone since)
    char path[300], line[200] = "", url[SERVER_LEN], last[SERVER_LEN];
    snprintf(path, sizeof path, "%s/proxy.txt", phone_dir());
    FILE *f = fopen(path, "r"); if (!f) return;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    if (server_address(line, url, sizeof url)) return;
    phone_pref_text("proxy_file", last, sizeof last, "");
    if (!strcmp(last, url)) return;
    phone_pref_set_text("proxy_file", url); phone_log("proxy.txt names a server"); set_own(url);
}
static void load_servers(void) {
    char own[SERVER_LEN], pick[SERVER_LEN];
    phone_pref_text("own_server", own, sizeof own, ""); phone_pref_text("server", pick, sizeof pick, "");
    pthread_mutex_lock(&mu);
    nservers = 0;
    for (size_t i = 0; i < sizeof SERVERS_BUILTIN / sizeof *SERVERS_BUILTIN; i++) servers_add(servers, &nservers, SERVERS_BUILTIN[i], SV_BUILTIN);
    if (own[0]) servers_add(servers, &nservers, own, SV_OWN);
    if (pick[0] && servers_add(servers, &nservers, pick, SV_FOUND) >= 0) snprintf(choice, sizeof choice, "%s", pick);
    snprintf(server_line, sizeof server_line, "%s", choice[0] ? PICK_LINE : AUTO_LINE);
    read_proxy_file();
    pthread_mutex_unlock(&mu);
}
// What came of asking a server. A good one keeps its place when it is only this video it can't give.
static void mark(const char *url, int kind, int ok, int this_only) {
    pthread_mutex_lock(&mu);
    int i = servers_find(servers, nservers, url);
    if (i >= 0 && !(this_only && servers[i].use[kind].ok > 0)) { servers_mark(servers, nservers, url, kind, ok, (long)time(NULL)); if (cur_page == PAGE_SERVER) dirty = 1; }
    pthread_mutex_unlock(&mu);
}
// Look in the public directory for servers the app doesn't know (every ten minutes at most). Returns how many were new.
static int directory(void) {
    pthread_mutex_lock(&mu); int due = !directory_at || time(NULL) - directory_at >= SERVER_REST; if (due) directory_at = time(NULL); pthread_mutex_unlock(&mu);
    if (!due) return 0;
    uint8_t *body = NULL; size_t n = 0; int r = net_ask(SERVERS_DIRECTORY, &body, &n, 1024 * 1024), k = -1, added = 0;
    char (*found)[SERVER_LEN] = malloc(MAX_SERVERS * sizeof *found);
    if (!r && found) {
        body[n] = 0; k = parse_directory((char *)body, found, MAX_SERVERS);
        pthread_mutex_lock(&mu);
        for (int i = 0; i < k; i++) { int had = nservers; servers_add(servers, &nservers, found[i], SV_FOUND); added += nservers > had; }
        if (added) dirty = 1;
        pthread_mutex_unlock(&mu);
    }
    phone_log("server directory: result %d, %d open to apps, %d new %s", r, k, added, r < 0 ? net_why : "");
    free(found); free(body);
    return added;
}
// Going through the servers for one request: each call gives the next one to ask in at.
struct ask { int kind, tried, looked; char at[SERVER_LEN], done[MAX_SERVERS + 4][SERVER_LEN]; };
static int ask_next(struct ask *a) {   // 0: there is one
    for (;;) {
        int order[MAX_SERVERS], found = 0;
        pthread_mutex_lock(&mu);
        int n = servers_order(servers, nservers, choice, a->kind, (long)time(NULL), order), automatic = !choice[0];
        for (int i = 0; i < n && !found && a->tried < MAX_SERVERS + 4; i++) {
            const char *u = servers[order[i]].url; int seen = 0;
            for (int k = 0; k < a->tried; k++) seen |= !strcmp(a->done[k], u);
            if (!seen) { snprintf(a->at, sizeof a->at, "%s", u); snprintf(a->done[a->tried++], SERVER_LEN, "%s", u); found = 1; }
        }
        pthread_mutex_unlock(&mu);
        if (found) return 0;
        if (!automatic || a->looked) return -1;
        a->looked = 1; if (!directory()) return -1;
    }
}

static void esc(char *out, size_t cap, const char *in) {
    size_t n = 0;
    for (; *in && n + 4 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') out[n++] = (char)c;
        else if (c == ' ') out[n++] = '+';
        else n += (size_t)snprintf(out + n, cap - n, "%%%02X", c);
    }
    out[n] = 0;
}
static void clock_text(char *out, size_t cap, double s) {
    int t = s < 0 ? 0 : (int)s;
    if (t >= 3600) snprintf(out, cap, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60); else snprintf(out, cap, "%d:%02d", t / 60, t % 60);
}

// ---- the player's reads: pieces of the instance's stream (all on the player's one thread)
static size_t origin_len(const char *url) { const char *h = strstr(url, "://"), *e = h ? strchr(h + 3, '/') : NULL; return e ? (size_t)(e - url) : strlen(url); }
// Is url on the backend that refused a read in the last two minutes?
static int on_refused(struct playback *o, const char *url) {
    if (!o->refused[0] || time(NULL) - o->refused_at > 120) return 0;
    size_t n = origin_len(url); return n == strlen(o->refused) && !strncmp(url, o->refused, n);
}
// Ask the proxy for the video's stream addresses again. 0: both streams have new ones.
static int refresh_streams(struct playback *o) {
    if (o->refreshes >= 20) return -1;
    o->refreshes++;
    char url[400]; snprintf(url, sizeof url, "%s/api/v1/videos/%s?local=true", o->proxy, o->id);
    uint8_t *body = NULL; size_t n = 0; struct streams *st = malloc(sizeof *st);
    int r = st ? net_get(url, &body, &n, 2 * 1024 * 1024, NULL) : -1, e = -9;
    if (!r) { body[n] = 0; e = parse_streams((char *)body, st); absolute_url(o->proxy, st->video, sizeof st->video); absolute_url(o->proxy, st->audio, sizeof st->audio); }
    int ok = !r && !e && st->video_itag == o->v.itag && st->video_bytes == o->v.size && (!o->a.size || (st->audio_itag == o->a.itag && st->audio_bytes == o->a.size));
    phone_log("stream addresses asked again (%d): result %d, streams %d, %s", o->refreshes, r, e, ok ? "the same streams" : "not usable");
    if (ok) { snprintf(o->v.api, sizeof o->v.api, "%s", st->video); snprintf(o->a.api, sizeof o->a.api, "%s", st->audio); o->v.pinned = o->a.pinned = 0; }
    free(body); free(st);
    return ok ? 0 : -1;
}
// Find the address that answers for stream s and keep it. move: the backend it was on refused, find another.
// 0: pinned; else the last failure (as net_get_range's).
static int pin(struct netsrc *s, int move) {
    struct playback *o = s->pb; long long total = -1; int r = -1;
    if (!move) {
        r = net_resolve(s->api, s->url, sizeof s->url, &total);
        if (r && s->fails++ < 12) phone_log("%s stream: finding its address failed: %d %s", s->what, r, net_why);
        if (!r && !on_refused(o, s->url)) { s->pinned = 1; phone_log("%s stream is at %.*s", s->what, (int)origin_len(s->url), s->url); return 0; }
    }
    char lv[400]; snprintf(lv, sizeof lv, "%s/latest_version?id=%s&itag=%d&local=true", o->proxy, o->id, s->itag);
    time_t t0 = time(NULL);
    for (int roll = 0; roll < 6 && time(NULL) - t0 < 20; roll++) {   // the proxy picks a backend at each request
        if (roll) usleep(400000);
        r = net_resolve(lv, s->url, sizeof s->url, &total);
        if (r) { if (s->fails++ < 12) phone_log("%s stream: asking for another backend failed: %d %s", s->what, r, net_why); continue; }
        if (total != s->size) { if (s->fails++ < 12) phone_log("%s stream: the proxy offered another stream (%lld bytes, not %lld)", s->what, total, s->size); r = -1; continue; }
        if (on_refused(o, s->url)) { r = -403; continue; }
        s->pinned = 1; phone_log("%s stream moved to %.*s", s->what, (int)origin_len(s->url), s->url); return 0;
    }
    // no other backend (a proxy with one, or without latest_version): new addresses from the API, wherever they lead
    if (!refresh_streams(o) && !(r = net_resolve(s->api, s->url, sizeof s->url, &total))) { s->pinned = 1; phone_log("%s stream is at %.*s again", s->what, (int)origin_len(s->url), s->url); return 0; }
    return r ? r : -1;
}
static int src_read(void *ctx, int64_t off, uint8_t *buf, int len) {
    struct netsrc *s = ctx; struct playback *o = s->pb; int n = -1, move = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        if (s->pinned && on_refused(o, s->url)) { s->pinned = 0; move = 1; }   // the other stream found this backend refusing
        if (!s->pinned && (n = pin(s, move))) break;
        if (o->spoil) {   // the "probestale" test: make this address one the backend refuses
            char *x = strstr(s->url, "expire="); if (x) x[7] = '0';
            o->spoil = 0; phone_log("probe: %s stream's address spoiled", s->what);
        }
        n = net_get_range(s->url, off, len, buf);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (n > 0) {
            if (s->reads++ < 4) phone_log("%s stream: %d bytes at %lld in %ld ms", s->what, n, (long long)off, (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000));
            return n;
        }
        if (s->fails++ < 12) phone_log("%s stream read at %lld failed: %d %s", s->what, (long long)off, n, net_why);
        if (n != -403 && n != -404 && n != -410) break;   // (anything else: the player tries the read again)
        snprintf(o->refused, sizeof o->refused, "%.*s", (int)origin_len(s->url), s->url); o->refused_at = time(NULL);
        phone_log("%s refuses this video: moving", o->refused);
        s->pinned = 0; move = 1;
    }
    return n;
}
// ---- a live broadcast: the next piece when the player has used up the last
static int live_read(void *ctx, int64_t off, uint8_t *buf, int len) {
    struct livesrc *s = ctx; (void)off;
    if (s->pos >= s->len) {
        free(s->seg); s->seg = NULL; s->len = s->pos = 0;
        char url[URL_MAX]; if (segment_url(s->url, s->sq, url, sizeof url)) return -1;
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        uint8_t *body = NULL; size_t n = 0; int r = net_get(url, &body, &n, 16 * 1024 * 1024, NULL);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (r || !n) {
            free(body);
            if (!r) {   // answered with nothing: not broadcast yet (the server waits some seconds before it says so)
                if (++s->empty >= 8) { phone_log("live %s: nothing new for a minute, the broadcast seems over", s->what); return PLAYER_READ_END; }
                usleep(300000); return 0;
            }
            if (s->fails < 12) phone_log("live %s piece %lld failed: %d %s", s->what, s->sq, r, r < 0 ? net_why : "");
            if (r == 403 || r == 404 || r == 410 || ++s->fails >= 4) return -1;   // (the app opens the broadcast again)
            usleep(700000); return 0;
        }
        if (s->got++ < 3 || s->got % 24 == 0) phone_log("live %s piece %lld: %u bytes in %ld ms", s->what, s->sq, (unsigned)n, (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000));
        s->seg = body; s->len = n; s->sq++; s->empty = s->fails = 0;
    }
    size_t k = s->len - s->pos; if (k > (size_t)len) k = (size_t)len;
    memcpy(buf, s->seg + s->pos, k); s->pos += k;
    return (int)k;
}
// One of a live video's two playlists: where its newest piece is. 0, or why not (a line for the phone).
static int live_tail(const char *base, const char *playlist, const char *what, struct hls_tail *t, char *why, size_t cap) {
    uint8_t *body = NULL; size_t n = 0; int r = net_get(playlist, &body, &n, 8 * 1024 * 1024, NULL), e = -9;
    if (!r) { body[n] = 0; e = parse_hls_media((char *)body, t); absolute_url(base, t->url, sizeof t->url); }
    phone_log("live %s playlist: result %d, %u bytes, read %d, newest piece %lld%s %s", what, r, (unsigned)n, e, e ? 0 : t->sq, !e && t->ended ? " (ended)" : "", r < 0 ? net_why : "");
    free(body);
    if (r > 0) snprintf(why, cap, "The server answered %d for the live %s.", r, what);
    else if (r) snprintf(why, cap, "Couldn't reach the server for the live %s.", what);
    else if (e) snprintf(why, cap, "The live %s isn't in a form the phone can follow.", what);
    else if (t->ended) snprintf(why, cap, "This broadcast has ended.");
    return r || e || t->ended;
}
// Set up o's two live streams from the video's HLS address: 0, or why not.
static int live_open(struct playback *o, const char *hls, char *why, size_t cap) {
    char *url = malloc(URL_MAX + 16); struct hls *h = malloc(sizeof *h); struct hls_tail *tv = malloc(sizeof *tv), *ta = malloc(sizeof *ta);
    uint8_t *body = NULL; size_t n = 0; int bad = 1;
    if (url && h && tv && ta) {
        snprintf(url, URL_MAX + 16, "%s%clocal=true", hls, strchr(hls, '?') ? '&' : '?');   // (local: every address in it on the proxy)
        int r = net_get(url, &body, &n, 1024 * 1024, NULL), e = -9;
        if (!r) { body[n] = 0; e = parse_hls_master((char *)body, h); absolute_url(o->proxy, h->video, sizeof h->video); absolute_url(o->proxy, h->audio, sizeof h->audio); }
        phone_log("live master playlist: result %d, %u bytes, read %d: %d lines, sound %s %s", r, (unsigned)n, e, e ? 0 : h->height, !e && h->audio[0] ? "apart" : "none", r < 0 ? net_why : "");
        if (r) snprintf(why, cap, "The server didn't give this broadcast's streams (%d).", r);
        else if (e) snprintf(why, cap, "This broadcast isn't offered in a form the phone can play.");
        else if (!live_tail(o->proxy, h->video, "picture", tv, why, cap) && (!h->audio[0] || !live_tail(o->proxy, h->audio, "sound", ta, why, cap))) {
            // two pieces back from the newest both have: there is always something to read, about 15 s behind
            long long sq = (h->audio[0] && ta->sq < tv->sq ? ta->sq : tv->sq) - 2; long long total;
            o->lv.what = "picture"; o->la.what = "sound"; o->lv.sq = o->la.sq = sq;
            if (segment_url(tv->url, sq, url, URL_MAX) || (r = net_resolve(url, o->lv.url, sizeof o->lv.url, &total))) snprintf(why, cap, "The live picture couldn't be reached (%d).", r);
            else if (h->audio[0] && (segment_url(ta->url, sq, url, URL_MAX) || (r = net_resolve(url, o->la.url, sizeof o->la.url, &total)))) snprintf(why, cap, "The live sound couldn't be reached (%d).", r);
            else { bad = 0; phone_log("live: from piece %lld, picture at %.*s, sound at %.*s", sq, (int)origin_len(o->lv.url), o->lv.url, (int)origin_len(o->la.url), o->la.url); }
        }
    } else snprintf(why, cap, "Out of memory.");
    free(body); free(url); free(h); free(tv); free(ta);
    return bad;
}
static void close_playback(struct playback *o) { if (o) { player_close(o->p); free(o->lv.seg); free(o->la.seg); free(o); } }
static void *closer(void *arg) { close_playback(arg); return NULL; }
// Stop what is playing. The player's thread may be in the middle of a download, so it is closed off this thread.
static void stop_playback(void) {
    pthread_mutex_lock(&mu); struct playback *o = pb; pb = NULL; cancel_play = 1; pthread_mutex_unlock(&mu);   // (cancel_play: one still being opened stops at its next step)
    if (!o) return;
    pthread_t t; if (pthread_create(&t, NULL, closer, o)) close_playback(o); else pthread_detach(t);
    phone_log("playback stopped");
}

// ---- the jobs: one at a time, off the phone's thread
static int cancelled(void) { pthread_mutex_lock(&mu); int c = cancel_play; pthread_mutex_unlock(&mu); return c; }
static void list_job(struct job *job) {
    static struct video got[MAX_RESULTS];
    struct ask *a = calloc(1, sizeof *a); int r = -1, k = -1; char url[1200];
    if (a) a->kind = job->kind;
    while (a && !ask_next(a)) {
        if (a->tried > 1) { pthread_mutex_lock(&mu); snprintf(status, sizeof status, "Trying %s...", server_host(a->at)); pthread_mutex_unlock(&mu); }
        uint8_t *body = NULL; size_t n = 0;
        snprintf(url, sizeof url, "%s%s", a->at, job->path); r = net_ask(url, &body, &n, 2 * 1024 * 1024); k = -1;
        if (!r) { body[n] = 0; k = parse_results((char *)body, got, MAX_RESULTS); }   // (net.c leaves room: it grows the buffer whenever it fills)
        phone_log("list from %s: result %d (0 = HTTP 200), %u bytes, %s, %d results %s", server_host(a->at), r, (unsigned)n, r ? "-" : k < 0 ? "not JSON (a web page)" : "JSON", k < 0 ? 0 : k, r < 0 ? net_why : "");
        free(body); mark(a->at, a->kind, k < 0 ? -1 : 1, 0);
        if (k >= 0) break;
    }
    pthread_mutex_lock(&mu);
    if (k >= 0) {
        memcpy(videos, got, sizeof videos); count = k; selected = -1; nseg = 0; dirty = 1; list_gen++;
        if (k) snprintf(status, sizeof status, "%d result%s. Choose one to play.", k, k == 1 ? "" : "s");
        else snprintf(status, sizeof status, "No results.");
    }
    else if (!a || !a->tried) snprintf(status, sizeof status, "Couldn't start the request.");
    else if (a->tried > 1 || !choice[0]) snprintf(status, sizeof status, "None of %d servers answered. Check the console's network, or add a server of your own under Server.", a->tried);
    else if (r > 0) snprintf(status, sizeof status, "%s answered %d. Pick another under Server, or Automatic.", server_host(a->at), r);
    else if (!r) snprintf(status, sizeof status, "%s sent a web page (a browser check), not results. Pick another under Server, or Automatic.", server_host(a->at));
    else snprintf(status, sizeof status, "%s isn't answering. Pick another under Server, or Automatic.", server_host(a->at));
    pthread_mutex_unlock(&mu);
    free(a);
}
// Open the job's video on one server: the player, reading, or NULL and why not. *this_only: the server answered, and it
// is this video it doesn't have.
static struct playback *open_video(const struct job *job, const char *base, struct streams *st, char *why, size_t cap, int *this_only) {
    char url[400]; uint8_t *body = NULL; size_t n = 0; struct playback *np = NULL; const char *host = server_host(base);
    snprintf(url, sizeof url, "%s/api/v1/videos/%s?local=true", base, job->id);
    memset(st, 0, sizeof *st); why[0] = 0; *this_only = 0;
    int r = net_ask(url, &body, &n, 2 * 1024 * 1024), e = -9;
    if (!r) { body[n] = 0; e = parse_streams((char *)body, st); absolute_url(base, st->video, sizeof st->video); absolute_url(base, st->audio, sizeof st->audio); absolute_url(base, st->hls, sizeof st->hls); }
    free(body);
    if (r > 0) { snprintf(why, cap, "%s answered %d for this video.", host, r); *this_only = r == 404; }
    else if (r) snprintf(why, cap, "Couldn't reach %s (%d).", host, r);
    else if (e == -2 && !st->hls[0]) { snprintf(why, cap, "This broadcast isn't offered in a form the phone can play."); *this_only = 1; }
    else if (e == -3) { snprintf(why, cap, "%s has no stream of this video that the phone can play.", host); *this_only = 1; }
    else if (e && e != -2) snprintf(why, cap, "The answer from %s for this video couldn't be read.", host);
    phone_log("video info from %s: result %d (0 = HTTP 200), %u bytes, streams %d: picture itag %d (%lld bytes), sound itag %d (%lld bytes), %d s %s",
              host, r, (unsigned)n, e, st->video_itag, st->video_bytes, st->audio_itag, st->audio_bytes, st->seconds, r < 0 ? net_why : "");
    if (why[0]) return NULL;
    if (!(np = calloc(1, sizeof *np))) { snprintf(why, cap, "Out of memory."); return NULL; }
    snprintf(np->id, sizeof np->id, "%s", job->id); snprintf(np->proxy, sizeof np->proxy, "%s", base); np->seconds = st->seconds ? st->seconds : job->seconds;
    if (!e) {
        snprintf(np->v.api, sizeof np->v.api, "%s", st->video); snprintf(np->a.api, sizeof np->a.api, "%s", st->audio);
        np->v.what = "picture"; np->a.what = "sound"; np->v.pb = np->a.pb = np;
        np->v.itag = st->video_itag; np->v.size = st->video_bytes; np->a.itag = st->audio_itag; np->a.size = st->audio[0] ? st->audio_bytes : 0;
        int p = pin(&np->v, 0);   // (some servers name streams they then refuse to send: that is found out here, while another can still be asked)
        struct player_src sv = {src_read, &np->v, st->video_bytes}, sa = {src_read, &np->a, st->audio_bytes};
        if (p) snprintf(why, cap, "%s doesn't send this video (%d).", host, p);
        else if (!(np->p = player_open(&sv, st->audio[0] ? &sa : NULL, np->seconds))) snprintf(why, cap, "The player couldn't start (out of memory).");
    } else {   // a live broadcast
        np->live = 1;
        if (!live_open(np, st->hls, why, cap)) {
            struct player_src sv = {live_read, &np->lv, -1}, sa = {live_read, &np->la, -1};
            np->p = player_open(&sv, np->la.url[0] ? &sa : NULL, 0);
            if (!np->p) snprintf(why, cap, "The player couldn't start (out of memory).");
        }
    }
    if (!np->p) { free(np); np = NULL; }
    return np;
}
static void play_job(struct job *job) {
    // the video's streams, then the player, then its SponsorBlock segments
    static struct streams st; struct playback *np = NULL; char why[220] = "", first[220] = "";
    struct ask *a = calloc(1, sizeof *a); int this_only = 0;
    if (a) a->kind = SK_VIDEO;
    while (a && !cancelled() && !ask_next(a)) {
        if (a->tried > 1) { pthread_mutex_lock(&mu); snprintf(detail, sizeof detail, "Trying %s...", server_host(a->at)); pthread_mutex_unlock(&mu); }
        np = open_video(job, a->at, &st, why, sizeof why, &this_only);
        mark(a->at, SK_VIDEO, np ? 1 : -1, this_only);
        if (np) break;
        if (!first[0]) snprintf(first, sizeof first, "%s", why);
    }
    pthread_mutex_lock(&mu);
    struct playback *stale = np && cancel_play ? np : pb;   // (backed out of while it was being opened: it doesn't play)
    if (stale == np) np = NULL;
    pb = np; nseg = 0;
    if (np) snprintf(detail, sizeof detail, "%s", np->live ? "Live broadcast, about 15 seconds behind." : st.audio[0] ? " " : "This video has no sound stream the phone can play.");
    else if (a && a->tried > 1) snprintf(detail, sizeof detail, "%s %d other server%s couldn't play it either.", first, a->tried - 1, a->tried == 2 ? "" : "s");
    else snprintf(detail, sizeof detail, "%s%s", first[0] ? first : "Couldn't start the request.", choice[0] ? " Pick another under Server, or Automatic." : "");
    pthread_mutex_unlock(&mu);
    close_playback(stale); free(a);
    if (!np || np->live) return;
    char url[400]; uint8_t *body = NULL; size_t n = 0; snprintf(url, sizeof url, SB "/api/skipSegments?videoID=%s&categories=%s", job->id, SB_CATS);
    int r = net_ask(url, &body, &n, 256 * 1024);
    if (!r) body[n] = 0;
    pthread_mutex_lock(&mu);
    if (pb == np) {
        nseg = r ? 0 : parse_segments((char *)body, seg_start, seg_end, MAX_SEGS);
        phone_log("segments: result %d (0 = HTTP 200, 404 = none), %d marked %s", r, nseg, r < 0 ? net_why : "");
        if (nseg) snprintf(detail, sizeof detail, "SponsorBlock: %d marked section%s in this video.", nseg, nseg == 1 ? "" : "s");
        else if (!r || r == 404) snprintf(detail, sizeof detail, "SponsorBlock: no marked sections in this video.");
        else snprintf(detail, sizeof detail, "SponsorBlock lookup failed (%d).", r);
    }
    pthread_mutex_unlock(&mu);
    free(body);
}
static void *worker(void *arg) {
    struct job *job = arg;
    close_playback(job->old);
    if (job->kind == JOB_PLAY) play_job(job); else list_job(job);
    pthread_mutex_lock(&mu); busy = 0; pthread_mutex_unlock(&mu);
    free(job);
    return NULL;
}

// The Server page's check: a search for "test" and a public video ("Me at the zoo") on every server, one after the other.
#define CHECK_VIDEO "jNQXAC9IVRw"
static void *checker(void *arg) {
    (void)arg; directory();
    struct streams *st = malloc(sizeof *st); struct video *v = malloc(sizeof *v * MAX_RESULTS); char *to = malloc(URL_MAX);
    for (int i = 0; st && v && to; i++) {
        char base[SERVER_LEN], url[300]; uint8_t *body = NULL; size_t n = 0; int plays = 0;
        pthread_mutex_lock(&mu);
        int more = i < nservers; if (more) { memcpy(base, servers[i].url, sizeof base); snprintf(check_text, sizeof check_text, "%d of %d", i + 1, nservers); }
        pthread_mutex_unlock(&mu);
        if (!more) break;
        snprintf(url, sizeof url, "%s/api/v1/search?q=test&type=video", base);
        int r = net_ask(url, &body, &n, 2 * 1024 * 1024), list = 0;
        if (!r) { body[n] = 0; list = parse_results((char *)body, v, MAX_RESULTS) > 0; }
        free(body); body = NULL; mark(base, SK_SEARCH, list ? 1 : -1, 0);
        int rv = r;
        if (r >= 0) {   // (nobody there: no second question)
            snprintf(url, sizeof url, "%s/api/v1/videos/" CHECK_VIDEO "?local=true", base); rv = net_ask(url, &body, &n, 2 * 1024 * 1024);
            if (!rv) { body[n] = 0; long long total; plays = !parse_streams((char *)body, st) && !absolute_url(base, st->video, sizeof st->video) && !net_resolve(st->video, to, URL_MAX, &total); }
            free(body);
        }
        mark(base, SK_VIDEO, plays ? 1 : -1, 0);
        phone_log("check of %s: search %d (%s), video %d (%s)", server_host(base), r, list ? "good" : "no", rv, plays ? "good" : "no");
    }
    free(st); free(v); free(to);
    pthread_mutex_lock(&mu); checking = 0; checked = 1; snprintf(check_text, sizeof check_text, "Done"); dirty = 1; pthread_mutex_unlock(&mu);
    return NULL;
}
static void check_servers(void) {
    pthread_mutex_lock(&mu); int was = checking; checking = 1; if (!was) snprintf(check_text, sizeof check_text, "Checking..."); pthread_mutex_unlock(&mu);
    if (was) return;
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1 << 20);
    if (pthread_create(&t, &at, checker, NULL)) { pthread_mutex_lock(&mu); checking = 0; snprintf(check_text, sizeof check_text, " "); pthread_mutex_unlock(&mu); } else pthread_detach(t);
    pthread_attr_destroy(&at);
}

// Start a job; 0: started. Called on the phone's thread. The job is freed here when it doesn't start.
static int start(struct job *job) {
    pthread_mutex_lock(&mu); int was = busy; if (!was) { busy = 1; read_proxy_file(); } pthread_mutex_unlock(&mu);
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1 << 20);
    int bad = was || pthread_create(&t, &at, worker, job);
    pthread_attr_destroy(&at);
    if (bad) {
        if (!was) { pthread_mutex_lock(&mu); busy = 0; snprintf(status, sizeof status, "Couldn't start the request."); pthread_mutex_unlock(&mu); }
        if (job->old) { pthread_t c; if (pthread_create(&c, NULL, closer, job->old)) close_playback(job->old); else pthread_detach(c); }
        free(job);
        return -1;
    }
    pthread_detach(t);
    return 0;
}
static void set_status(const char *s) { pthread_mutex_lock(&mu); snprintf(status, sizeof status, "%s", s); pthread_mutex_unlock(&mu); }

static void search_more(const char *q, const char *more) {   // more: further API parameters ("&features=live")
    struct job *job = calloc(1, sizeof *job); char enc[800]; if (!job) return;
    esc(enc, sizeof enc, q); job->kind = JOB_SEARCH;
    snprintf(job->path, sizeof job->path, "/api/v1/search?q=%s&type=video%s", enc, more);
    if (!start(job)) { phone_log("search started"); set_status("Searching..."); }
}
static void search(const char *q) { search_more(q, ""); }
static void trending(void) {
    struct job *job = calloc(1, sizeof *job); if (!job) return;
    job->kind = JOB_TREND; snprintf(job->path, sizeof job->path, "/api/v1/trending");
    if (!start(job)) { phone_log("trending started"); set_status("Loading Trending..."); }
}
// Play video id from `at` seconds on (what was playing is closed by the job, off this thread). 0: started.
static int play_video(const char *id, int seconds, int at) {
    struct job *job = calloc(1, sizeof *job); if (!job) return -1;
    pthread_mutex_lock(&mu);
    int ok = !busy;
    if (ok) {
        nseg = 0; snprintf(detail, sizeof detail, "Loading the video...");
        job->kind = JOB_PLAY; job->seconds = seconds; snprintf(job->id, sizeof job->id, "%s", id);
        job->old = pb; pb = NULL; cancel_play = 0;
    }
    pthread_mutex_unlock(&mu);
    if (!ok) { free(job); return -1; }
    want_play = 1; pace_t = 0; shown_pictures = stalls = 0; skipped = 0; start_at = at; started = 0;
    return start(job);
}
// Pick result i and play it. page: also go to the Video page.
static void pick(int i, int page) {
    char id[24] = ""; int seconds = 0;
    pthread_mutex_lock(&mu);
    pick_next = busy && cancel_play && page ? i : -1;   // (the last video is still being given up: this one is next)
    if (i >= 0 && i < count && !busy) {
        selected = i; snprintf(id, sizeof id, "%s", videos[i].id); seconds = videos[i].seconds;
        phone_text(1, videos[i].title); phone_text(2, videos[i].author);
    }
    pthread_mutex_unlock(&mu);
    if (!id[0]) return;
    phone_log("picked row %d", i); live_retries = 0;
    if (page) phone_page(PAGE_VIDEO);
    play_video(id, seconds, 0);
}

// ---- playback on the phone's thread: sound at the rate it plays, the picture that goes with it
static void play_tick(double now) {
    pthread_mutex_lock(&mu); struct playback *o = pb; int loading = busy && selected >= 0; pthread_mutex_unlock(&mu);   // (only this thread takes pb away)
    char state[64] = " ", where[64] = " ";
    if (headless && now > headless_until) { headless = 0; phone_log("probeplay: done"); stop_playback(); return; }
    if (o) {
        int st = player_state(o->p), visible = headless || phone_live_picture_visible();
        if (spoil_pending && started && !start_at) { o->spoil = 1; spoil_pending = 0; }
        if (start_at && st == PLAYER_PLAYING) { player_seek(o->p, start_at); phone_log("starting at %d s", start_at); start_at = 0; }
        double clock = player_clock(o->p), dur = player_duration(o->p);
        if (st == PLAYER_FAILED && o->live && live_retries < 5 && now - live_retry_t > 4) {   // a broadcast that broke off: open it again
            live_retry_t = now;
            if (!play_video(o->id, 0, 0)) { live_retries++; phone_log("live: opening the broadcast again (%d)", live_retries); return; }
        }
        if (st == PLAYER_FAILED && !o->marked) { o->marked = 1; mark(o->proxy, SK_VIDEO, -1, 0); }   // (a retry asks the others first)
        if (st == PLAYER_FAILED) { pthread_mutex_lock(&mu); snprintf(detail, sizeof detail, "Playback stopped: %s.", player_error(o->p)); pthread_mutex_unlock(&mu); }
        if (st == PLAYER_PLAYING && visible && want_play) {
            pthread_mutex_lock(&mu);   // a marked segment starts here: go to its end
            int to = -1; if (autoskip) for (int i = 0; i < nseg; i++) if (clock >= seg_start[i] && clock < seg_end[i] - 1) to = seg_end[i];
            pthread_mutex_unlock(&mu);
            if (to >= 0) { player_seek(o->p, to); skipped++; pace_t = 0; phone_log("skipped a marked segment: %.0f s -> %d s", clock, to); }
            if (!pace_t) { pace_t = now; pace_frames = 0; }
            long due = (long)((now - pace_t) * 48000) + LEAD - pace_frames;
            if (due > 9600) { pace_t = now; pace_frames = 0; due = LEAD; stalls++; }   // a hitch: count from here instead of racing to catch up
            while (due >= 192) {
                int want = due > 512 ? 512 : (int)due, got = player_audio(o->p, pcm, want);
                if (!got) { pace_t = 0; break; }   // loading or buffering: the clock waits
                if (volume < 100) { int g = volume * volume * 256 / 10000; for (int i = 0; i < got * 2; i++) pcm[i] = (int16_t)(pcm[i] * g >> 8); }   // (squared: even steps to the ear)
                if (audio_h > 0 && !headless) phone_audio_write(audio_h, pcm, (unsigned)got);
                pace_frames += got; due -= got; started = 1;
            }
        } else pace_t = 0;
        if (visible && player_frame(o->p, frame)) { shown_pictures++; if (!headless) phone_picture(0, frame, BC7_BYTES); }
        int buffering = player_buffering(o->p);
        snprintf(state, sizeof state, "%s", st == PLAYER_FAILED ? "Stopped: Cross retries" : st == PLAYER_ENDED ? "Ended" : !want_play ? "Paused" : buffering ? "Loading..." : "Playing");
        char a[24], b[24]; clock_text(a, sizeof a, clock); clock_text(b, sizeof b, dur);
        if (o->live) snprintf(where, sizeof where, "LIVE  %s", a); else if (dur > 0) snprintf(where, sizeof where, "%s / %s", a, b); else snprintf(where, sizeof where, "%s", a);
        if (now - log_t > (headless ? 2 : 10) && visible) {
            log_t = now;
            phone_log("play: %s at %.1f s of %.0f s, %ld pictures shown, %ld hitches, %d skipped", state, clock, dur, shown_pictures, stalls, skipped);
        }
    } else if (loading) snprintf(state, sizeof state, "Loading...");
    char vol[16]; if (volume) snprintf(vol, sizeof vol, "%d%%", volume); else snprintf(vol, sizeof vol, "Muted");
    phone_text(3, vol); phone_text(5, state); phone_text(6, where); phone_text(7, autoskip ? "On" : "Off");
    if (restore) {   // back to the video's page after the phone came back
        if (!o && !loading) restore = 0;
        else if (phone_live_picture_visible()) { restore = 0; phone_log("back on the video's page"); }
        else if (phone_shown() == 1 && now - restore_t > 0.4) { restore_t = now; if (++restore_tries > 12) restore = 0; else phone_page(PAGE_VIDEO); }
    }
}

static void paint(void) {
    pthread_mutex_lock(&mu);
    phone_text(0, status); phone_text(4, cur_page == PAGE_SERVER ? server_line : detail);
    phone_text(8, choice[0] ? server_host(choice) : "Automatic"); phone_text(9, check_text);
    static int shown_gen; if (shown_gen != list_gen) { shown_gen = list_gen; if (cur_page != PAGE_SERVER) list_top = 1; }
    if (dirty && cur_page == PAGE_SERVER) {   // Automatic, then the servers (icon 1: the one in use)
        phone_list_row(0, 0, !choice[0], "Automatic", choice[0] ? "Moves on when a server doesn't answer" : "In use. Moves on when a server doesn't answer"); phone_list_value(0, 0, 0);
        for (int i = 0; i < nservers; i++) {
            char sub[96]; int used = !strcmp(choice, servers[i].url); snprintf(sub, sizeof sub, "%s%s%s", used ? "In use. " : "", servers[i].from == SV_OWN ? "Yours. " : "", server_note(&servers[i]));
            phone_list_row(0, i + 1, used, server_host(servers[i].url), sub); phone_list_value(0, i + 1, 0);
        }
        phone_list_count(0, nservers + 1); dirty = 0;
    } else if (dirty) {
        for (int i = 0; i < count; i++) {
            char sub[128]; if (videos[i].live) snprintf(sub, sizeof sub, "LIVE - %s", videos[i].author);
            phone_list_row(0, i, 1, videos[i].title, videos[i].live ? sub : videos[i].author); phone_list_value(0, i, videos[i].seconds * 1000);
        }
        phone_list_count(0, count); dirty = 0;
    }
    if (list_top) { phone_list_focus(0, list_top - 1); list_top = 0; }   // (a list starts with its selector nowhere: the first presses would do nothing)
    pthread_mutex_unlock(&mu);
}

void app_init(void) {
    load_servers(); autoskip = phone_pref_int("autoskip", 1);
    volume = phone_pref_int("volume", 100); if (volume < 0 || volume > 100) volume = 100; volume -= volume % 10;
    phone_log("server: %s, %d known, lists %s", choice[0] ? choice : "automatic", nservers, phone_lists_supported() ? "on" : "off");
    paint();
}
// A console check asked for by an empty file in the app's folder. Not while the app is on the phone: a check plays
// its own video, which would take the place of the one being watched.
static int probe(const char *name) {
    if (!phone_trigger(name)) return 0;
    if (phone_shown() == 1) { phone_log("%s ignored: the app is on the phone", name); return 0; }
    return 1;
}
void app_tick(double now) {
    tick_now = now;
    if (audio_h <= 0 && (phone_host_caps() & PH_CAP_AUDIO)) audio_h = phone_audio_open(PHONE_AUDIO_TV | PHONE_AUDIO_APP_SHOWN);
    if (probe("probe")) search("test");
    if (probe("probetrend")) trending();
    if (probe("probeplay")) { headless = 1; headless_until = now + 20; log_t = now; pick(0, 0); }
    if (probe("probelive")) { pthread_mutex_lock(&mu); live_probe = list_gen + 1; pthread_mutex_unlock(&mu); search_more("live news", "&features=live"); }
    if (live_probe) {   // (its list has come: play the first for 45 s, unseen)
        pthread_mutex_lock(&mu); int ready = list_gen >= live_probe && !busy && count > 0; pthread_mutex_unlock(&mu);
        if (ready) { live_probe = 0; headless = 1; headless_until = now + 45; log_t = now; pick(0, 0); }
    }
    int stale = probe("probestale");   // probeskip, and once it plays its stream addresses are spoiled
    if (stale || probe("probeskip")) {   // a video with marked sections (the first: 99 - 123 s), from 93 s
        pthread_mutex_lock(&mu);
        memset(&videos[0], 0, sizeof videos[0]); snprintf(videos[0].id, sizeof videos[0].id, "3PGKMwgjla0"); snprintf(videos[0].title, sizeof videos[0].title, "SponsorBlock test");
        videos[0].seconds = 1426; if (count < 1) count = 1; dirty = 1;
        pthread_mutex_unlock(&mu);
        headless = 1; headless_until = now + (stale ? 45 : 30); log_t = now; pick(0, 0); start_at = 93; spoil_pending = stale;
    }
    if (!said_live && phone_live()) { said_live = 1; phone_log("live picture %s, sound %s", phone_live_picture_supported() ? "supported" : "NOT supported by this host", audio_h > 0 ? "open" : "not open"); }
    if (pick_next >= 0) { pthread_mutex_lock(&mu); int ready = !busy; pthread_mutex_unlock(&mu); if (ready) { int i = pick_next; pick_next = -1; if (cur_page == 0) pick(i, 1); } }
    play_tick(now);
    paint();
}
// The keyboard's answer to "Your server's address"
static void typed_server(const char *text) {
    char url[SERVER_LEN]; while (isspace((unsigned char)*text)) text++;
    int none = !*text || !strcasecmp(text, "https://") || !strcasecmp(text, "http://");
    pthread_mutex_lock(&mu);
    if (none) set_own("");
    else if (server_address(text, url, sizeof url)) snprintf(server_line, sizeof server_line, "That isn't a server address. It looks like https://my.server or 192.168.1.20:3000.");
    else set_own(url);
    pthread_mutex_unlock(&mu);
}
void app_event(int ev) {
    if ((headless || live_probe) && (PHONE_EV_IS_ROW(ev) || ev == EV_FT_SEARCH || ev == EV_FT_TRENDING)) {   // someone is using the app: a running check gives way
        headless = 0; live_probe = 0; phone_log("check ended: the app is in use");
    }
    pthread_mutex_lock(&mu); struct playback *o = pb; pthread_mutex_unlock(&mu);
    if (ev == EV_FT_SEARCH) { if (!phone_text_input("Search YouTube", "", 80)) text_for_server = 0; }
    else if (ev == PHONE_EV_TEXT) {
        char q[800]; int ok = phone_text_input_result(q, sizeof q) == PHONE_TEXT_OK;
        if (ok && text_for_server) typed_server(q); else if (ok && q[0]) search(q);
    }
    else if (ev == EV_FT_SERVER) phone_page(PAGE_SERVER);
    else if (ev == EV_FT_ADD) {
        char own[SERVER_LEN]; pthread_mutex_lock(&mu); int i = own_index(); snprintf(own, sizeof own, "%s", i >= 0 ? servers[i].url : "https://"); pthread_mutex_unlock(&mu);
        if (!phone_text_input("Your server's address (empty: none)", own, 100)) text_for_server = 1;
    }
    else if (ev == EV_FT_CHECK) check_servers();
    else if (ev == EV_FT_TRENDING) trending();
    else if (PHONE_EV_IS_ROW(ev) && cur_page == PAGE_SERVER) {
        int i = PHONE_EV_ROW_OF(ev) - 1;
        pthread_mutex_lock(&mu); if (i < nservers) choose(i < 0 ? "" : servers[i].url); pthread_mutex_unlock(&mu);
    }
    else if (PHONE_EV_IS_ROW(ev)) pick(PHONE_EV_ROW_OF(ev), 1);
    else if (ev == EV_FT_PLAYPAUSE) {
        int st = o ? player_state(o->p) : -1;
        if (!o) { if (selected >= 0) pick(selected, 0); }   // (no server had it: ask them again)
        else if (st == PLAYER_FAILED) { phone_log("retry from %.0f s", player_clock(o->p)); play_video(o->id, o->seconds, (int)player_clock(o->p)); }   // (o stays valid: this thread is the one that would take it away)
        else if (st == PLAYER_ENDED) { player_seek(o->p, 0); want_play = 1; }
        else if (!started) { want_play = 1; phone_log("still loading: it plays by itself"); }   // (a press meant as "play" must not pause it)
        else { want_play = !want_play; phone_log(want_play ? "play" : "pause"); }
        pace_t = 0;
    }
    else if (ev == EV_FT_SEEK || ev == (PHONE_EV_LEFT | EV_FT_SEEK)) {   // Left: back, Right or Cross: on; held: bigger steps
        if (o) {
            int rep = phone_repeat(), step = SEEK_STEP * (1 + (rep > 5 ? 5 : rep));
            player_seek(o->p, player_clock(o->p) + (ev == EV_FT_SEEK ? step : -step)); pace_t = 0;
        }
    }
    else if (ev == EV_FT_AUTOSKIP) { autoskip = !autoskip; phone_pref_set_int("autoskip", autoskip); }
    else if (ev == EV_FT_VOLUME || ev == (PHONE_EV_LEFT | EV_FT_VOLUME)) {   // Left: down, Right or Cross: up
        volume += ev == EV_FT_VOLUME ? 10 : -10; if (volume < 0) volume = 0; if (volume > 100) volume = 100;
        phone_pref_set_int("volume", volume);
    }
    else if (ev == PHONE_EV_PAGE(PAGE_VIDEO)) cur_page = PAGE_VIDEO;
    else if (ev == PHONE_EV_PAGE(PAGE_SERVER)) {
        cur_page = PAGE_SERVER; list_top = 1;
        pthread_mutex_lock(&mu); dirty = 1; int look = !checked && !choice[0]; pthread_mutex_unlock(&mu);
        if (look) check_servers();   // (with a server picked, the others are only asked when Check servers is pressed)
    }
    else if (ev == PHONE_EV_PAGE(0)) {
        cur_page = 0; list_top = selected >= 0 ? selected + 1 : 1;
        // Browse again: either Back on the Video page (the video is over), or the host opening the app anew after the
        // phone was away (it comes while the app isn't shown yet, or right after): then the video stays
        pthread_mutex_lock(&mu); int have = pb != NULL || (busy && selected >= 0); dirty = 1; pthread_mutex_unlock(&mu);
        int reopened = phone_shown() != 1 || tick_now - shown_t < 1.5;
        if (headless || !have) ;
        else if (reopened) { restore = 1; restore_tries = 0; restore_t = tick_now - 1; phone_log("the app was opened again: the video stays"); }
        else stop_playback();
    }
    else if (ev == PHONE_EV_SHOWN) {
        pthread_mutex_lock(&mu); int have = pb != NULL || (busy && selected >= 0); dirty = 1; pthread_mutex_unlock(&mu);
        shown_t = tick_now;
        if (have && !headless) { restore = 1; restore_tries = 0; restore_t = tick_now - 1; }
    }
}
