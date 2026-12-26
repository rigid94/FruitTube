// PC test of the whole app on FruitBasket's desktop phone (sdk/desktop): `make test`. The network is made up here:
// every server answers, refuses or is gone as the test says. The player is a stand-in too (test_player.c tests it).
#include <pthread.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>
#include "phone_desktop.h"
#include "app_gen.h"
#include "net.h"
#include "servers.h"
#include "video/player.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d (%s): ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)
static const struct desktop_screen *s;

// ---- the made-up network
enum { GONE = -2, WEB = 1 };   // else an HTTP status
struct site { const char *host; int search, trend, video, stream; int asked; };
static struct site sites[] = {
    {"yt.chocolatemoo53.com", 200, 200, 200, 206, 0}, {"invidious.ducks.party", 200, 200, 404, 206, 0}, {"invidious.materialio.us", 200, 200, 500, 206, 0},
    {"invidious.f5.si", 200, 200, 403, 206, 0}, {"new.example.org", 200, 200, 200, 206, 0}, {"192.168.1.20:3000", 200, 200, 200, 206, 0}};
static pthread_mutex_t nm = PTHREAD_MUTEX_INITIALIZER;
static char asked[200][300]; static int nasked, directory_up = 1, relative_urls, slow_ms; static char directory_text[1000];
char net_why[96];
static struct site *site(const char *host) { for (size_t i = 0; i < sizeof sites / sizeof *sites; i++) if (!strncmp(host, sites[i].host, strlen(sites[i].host))) return &sites[i]; return NULL; }
static int text(uint8_t **out, size_t *n, const char *t) { *n = strlen(t); *out = malloc(*n + 1); memcpy(*out, t, *n + 1); return 0; }
int net_ask(const char *url, uint8_t **out, size_t *n, size_t max) {
    *out = NULL; *n = 0; pthread_mutex_lock(&nm); if (nasked < 200) snprintf(asked[nasked++], 300, "%s", url); int ms = slow_ms; pthread_mutex_unlock(&nm);
    if (ms) usleep((useconds_t)ms * 1000);
    if (strstr(url, "api.invidious.io")) return directory_up ? text(out, n, directory_text) : NET_ECONNECT;
    if (strstr(url, "sponsor.ajay.app")) return 404;
    struct site *w = site(server_host(url)); if (!w) return NET_ECONNECT;
    w->asked++;
    int is_video = strstr(url, "/videos/") != NULL, how = is_video ? w->video : strstr(url, "/trending") ? w->trend : w->search;
    if (how == WEB) return text(out, n, "<!doctype html><html></html>");
    if (how != 200) return how;
    if (!is_video) { char t[300]; snprintf(t, sizeof t, "[{\"title\":\"One from %s\",\"videoId\":\"aaaaaaaaaaa\",\"author\":\"A\",\"lengthSeconds\":60},{\"title\":\"Two\",\"videoId\":\"bbbbbbbbbbb\",\"author\":\"B\",\"lengthSeconds\":61}]", w->host); return text(out, n, t); }
    char t[900], base[200] = ""; if (!relative_urls) snprintf(base, sizeof base, "%.*s", (int)(strstr(url, "/api/") - url), url);
    snprintf(t, sizeof t, "{\"lengthSeconds\":60,\"adaptiveFormats\":[{\"itag\":\"133\",\"url\":\"%s/videoplayback?itag=133\",\"clen\":\"1000\"},{\"itag\":\"140\",\"url\":\"%s/videoplayback?itag=140\",\"clen\":\"500\"}]}", base, base);
    return text(out, n, t);
}
int net_get(const char *url, uint8_t **out, size_t *n, size_t max, volatile uint32_t *got) { return net_ask(url, out, n, max); }
int net_get_range(const char *url, int64_t off, int len, uint8_t *out) { return -403; }
static char resolved[300];
int net_resolve(const char *url, char *out, size_t cap, long long *total) {
    struct site *w = site(server_host(url)); snprintf(out, cap, "%s", url); pthread_mutex_lock(&nm); snprintf(resolved, sizeof resolved, "%s", url); pthread_mutex_unlock(&nm);
    *total = strstr(url, "itag=133") ? 1000 : 500;
    return !w ? NET_ECONNECT : w->stream == 206 ? 0 : -w->stream;
}
static int hits(const char *what) { int k = 0; pthread_mutex_lock(&nm); for (int i = 0; i < nasked; i++) k += strstr(asked[i], what) != NULL; pthread_mutex_unlock(&nm); return k; }
static void forget(void) { pthread_mutex_lock(&nm); nasked = 0; pthread_mutex_unlock(&nm); }

// ---- the stand-in player
struct player { int st; }; static int players, player_fails;
player *player_open(const struct player_src *v, const struct player_src *a, double d) { player *p = calloc(1, sizeof *p); p->st = player_fails ? PLAYER_FAILED : PLAYER_PLAYING; __sync_fetch_and_add(&players, 1); return p; }
void player_close(player *p) { if (p) { __sync_fetch_and_sub(&players, 1); free(p); } }
int player_state(player *p) { return p->st; }
const char *player_error(player *p) { return "the test says so"; }
void player_seek(player *p, double t) {}
double player_clock(player *p) { return 7; }
double player_duration(player *p) { return 60; }
int player_audio(player *p, int16_t *o, int n) { return 0; }
int player_frame(player *p, uint8_t *b) { return 0; }
int player_buffering(player *p) { return 0; }

// ---- settings, kept as the console would
static struct { char k[32], v[200]; } prefs[16]; static int nprefs;
void test_pref_text(const char *key, char *buf, size_t n, const char *fallback) { for (int i = 0; i < nprefs; i++) if (!strcmp(prefs[i].k, key)) { snprintf(buf, n, "%s", prefs[i].v); return; } snprintf(buf, n, "%s", fallback); }
int test_pref_set_text(const char *key, const char *value) {
    int i = 0; while (i < nprefs && strcmp(prefs[i].k, key)) i++;
    if (i == nprefs) nprefs++;
    snprintf(prefs[i].k, sizeof prefs[i].k, "%s", key); snprintf(prefs[i].v, sizeof prefs[i].v, "%s", value); return 0;
}
static const char *pref(const char *k) { static char b[200]; test_pref_text(k, b, sizeof b, "-"); return b; }

static long skew; time_t test_time(time_t *t) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); time_t v = ts.tv_sec + skew; if (t) *t = v; return v; }
static void settle(void) { for (int i = 0; i < 60; i++) { usleep(5000); desktop_advance(100); } }
static int wait_text(int t, const char *what) { for (int i = 0; i < 400; i++) { desktop_advance(50); if (strstr(s->texts[t], what)) return 1; usleep(5000); } return 0; }
static void type(int ev, const char *t) { desktop_event(ev); CHECK(desktop_keyboard() != NULL, "no keyboard"); desktop_keyboard_finish(PHONE_TEXT_OK, t); desktop_advance(10); }
static void search(const char *q) { forget(); type(EV_FT_SEARCH, q); }
static void to(int page) { phone_page(page); desktop_advance(10); desktop_advance(10); }
static int row(const char *t) { for (int i = 0; i < s->row_count; i++) if (!strcmp(s->rows[i].title, t)) return i; return -1; }

static void start(void) { s = desktop_screen(); desktop_caps(PH_CAP_EXT | PH_CAP_ROWS | PH_CAP_SHOWN | PH_CAP_LIVE_PAGE | PH_CAP_LIVE_VISIBLE); desktop_start(); desktop_phone(1, 1, 1); desktop_advance(2000); }   // (Back in the first 1.5 s is the host opening the app again)

static void test_automatic(void) {
    start();
    CHECK(!strcmp(s->texts[8], "Automatic"), "server cell: %s", s->texts[8]);
    search("cats"); CHECK(wait_text(0, "2 results"), "%s", s->texts[0]);
    CHECK(strstr(s->rows[0].title, "yt.chocolatemoo53.com") && hits("/search") == 1, "%s, %d asked", s->rows[0].title, hits("/search"));
    CHECK(s->row_focus == 0, "selector on row %d", s->row_focus);
    // the first server goes down: the next one answers, and is asked first from then on
    sites[0].search = sites[0].trend = GONE;
    search("cats"); CHECK(wait_text(0, "2 results") && !strcmp(s->rows[0].title, "One from invidious.ducks.party"), "%s / %s", s->texts[0], s->rows[0].title);
    CHECK(hits("/search") == 2, "%d asked", hits("/search"));
    search("dogs"); settle(); CHECK(hits("/search") == 1 && hits("ducks") == 1, "%d asked: the dead one again?", hits("/search"));
    skew += SERVER_REST + 1; sites[0].search = sites[0].trend = 200;   // ten minutes on, it is back
    search("dogs"); settle(); CHECK(strstr(s->rows[0].title, "chocolate"), "%s", s->rows[0].title);
    // a server that starts showing a browser check, one that refuses
    sites[0].trend = WEB; sites[1].trend = 403; forget(); desktop_event(EV_FT_TRENDING); settle();
    CHECK(!strcmp(s->rows[0].title, "One from invidious.materialio.us"), "%s", s->rows[0].title);
    sites[0].trend = sites[1].trend = 200;
    // a video: the first server has it
    forget(); desktop_event(PHONE_EV_ROW(1)); settle(); CHECK(s->page == 1 && !strcmp(s->texts[1], "Two"), "page %d %s", s->page, s->texts[1]);
    CHECK(wait_text(5, "Playing") && hits("/videos/") == 1 && players == 1, "%s, %d asked, %d players", s->texts[5], hits("/videos/"), players);
    to(0); settle(); CHECK(players == 0, "%d players after Back", players); CHECK(s->row_focus == 1, "back on row %d, not the picked one", s->row_focus);
    // its video is refused: every known server is asked, then the directory's new one plays it
    sites[0].video = 403; forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(5, "Playing"), "%s / %s", s->texts[5], s->texts[4]);
    CHECK(hits("api.invidious.io") == 1 && hits("new.example.org/api/v1/videos") == 1 && hits("/videos/") == 5, "directory %d, new %d, all %d", hits("api.invidious.io"), hits("new.example.org"), hits("/videos/"));
    CHECK(!hits("closed.example.org") && !hits("onion"), "a server that isn't open to apps was asked");
    to(0); settle();
    forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(5, "Playing") && hits("/videos/") == 1 && hits("new.example.org") == 1, "the one that works isn't first: %d asked", hits("/videos/")); to(0); settle();
    // it names streams it doesn't send: that counts as not having the video
    sites[0].video = 200; sites[4].stream = 403; forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(5, "Playing") && hits("chocolatemoo53.com/api/v1/videos"), "%s", s->texts[4]); to(0); settle();
    sites[4].stream = 206;
    // nobody has it, and the player can ask again
    for (int i = 0; i < 6; i++) sites[i].video = 404;
    forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(4, "couldn't play it either"), "%s", s->texts[4]); printf("nobody has it: \"%s\"\n", s->texts[4]);
    sites[0].video = 200; desktop_event(EV_FT_PLAYPAUSE); CHECK(wait_text(5, "Playing"), "%s", s->texts[5]); to(0); settle();
    // no network at all
    for (int i = 0; i < 6; i++) sites[i].search = GONE;
    directory_up = 0; search("x"); CHECK(wait_text(0, "None of 5 servers answered"), "%s", s->texts[0]); printf("no network: \"%s\"\n", s->texts[0]);
    CHECK(s->row_count == 2, "the old results went away (%d rows)", s->row_count);
}
static void test_picker(void) {
    start(); desktop_event(EV_FT_SERVER); desktop_advance(10); desktop_advance(10);
    CHECK(s->page == 2 && s->row_count >= 5 && !strcmp(s->rows[0].title, "Automatic") && s->rows[0].icon == 1, "page %d, %d rows, %s", s->page, s->row_count, s->rows[0].title);
    CHECK(s->row_focus == 0, "selector on %d", s->row_focus);
    CHECK(wait_text(9, "Done"), "check: %s", s->texts[9]); desktop_advance(10);
    CHECK(s->row_count == 6, "%d rows (four, the directory's, Automatic)", s->row_count);
    CHECK(!strcmp(s->rows[1].subtitle, "Plays videos") && !strcmp(s->rows[2].subtitle, "Search only, no videos") && !strcmp(s->rows[5].subtitle, "Plays videos"), "%s / %s / %s", s->rows[1].subtitle, s->rows[2].subtitle, s->rows[5].subtitle);
    for (int i = 0; i < s->row_count; i++) printf("  [%c] %s - %s\n", s->rows[i].icon ? '*' : ' ', s->rows[i].title, s->rows[i].subtitle);
    // pick one: only that one is asked, also when it fails
    desktop_event(PHONE_EV_ROW(row("invidious.f5.si"))); desktop_advance(10); CHECK(!strcmp(s->texts[8], "invidious.f5.si") && s->rows[4].icon == 1 && !s->rows[0].icon, "%s", s->texts[8]);
    CHECK(!strcmp(pref("server"), "https://invidious.f5.si"), "kept: %s", pref("server"));
    to(0); search("cats"); CHECK(wait_text(0, "2 results") && hits("http") == 1 && hits("f5.si") == 1, "%d asked", hits("http"));
    CHECK(!strcmp(s->rows[0].title, "One from invidious.f5.si"), "the list still shows servers: %s", s->rows[0].title);
    forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(4, "f5.si answered 403"), "%s", s->texts[4]); CHECK(hits("http") == 1, "%d asked: a picked server must be the only one", hits("http")); printf("picked, refuses: \"%s\"\n", s->texts[4]);
    to(0); sites[3].search = GONE; search("cats"); CHECK(wait_text(0, "isn't answering") && hits("http") == 1, "%s", s->texts[0]); printf("picked, gone: \"%s\"\n", s->texts[0]);
    // a server of one's own: typed without a scheme, on the home network, giving addresses without its name
    to(2); type(EV_FT_ADD, "not a server"); CHECK(strstr(s->texts[4], "isn't a server address"), "%s", s->texts[4]); CHECK(!strcmp(s->texts[8], "invidious.f5.si"), "%s", s->texts[8]);
    type(EV_FT_ADD, " 192.168.1.20:3000/ "); CHECK(!strcmp(s->texts[8], "192.168.1.20:3000") && !strcmp(s->rows[1].title, "192.168.1.20:3000") && !strncmp(s->rows[1].subtitle, "In use. Yours.", 14), "%s / %s / %s", s->texts[8], s->rows[1].title, s->rows[1].subtitle);
    CHECK(!strcmp(pref("own_server"), "http://192.168.1.20:3000"), "%s", pref("own_server"));
    relative_urls = 1; to(0); search("cats"); wait_text(0, "2 results"); forget(); desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(5, "Playing") && !strncmp(resolved, "http://192.168.1.20:3000/videoplayback", 38), "%s, stream at %s", s->texts[4], resolved);
    CHECK(hits("http") - hits("sponsor") == 1, "%d asked", hits("http")); to(0); settle();
    // and gone again
    to(2); type(EV_FT_ADD, ""); CHECK(row("192.168.1.20:3000") < 0 && !strcmp(s->texts[8], "Automatic") && s->rows[0].icon == 1, "%s", s->texts[8]);
    CHECK(!pref("own_server")[0] && !pref("server")[0], "still kept");
}
static void test_kept(void) {   // what was picked is there after a restart; the page doesn't ask the other servers by itself
    test_pref_set_text("own_server", "https://my.server"); test_pref_set_text("server", "https://found.example.net");
    start(); CHECK(!strcmp(s->texts[8], "found.example.net"), "%s", s->texts[8]); to(2); settle();
    CHECK(row("my.server") == 1 && row("found.example.net") == 6, "rows %d %d", row("my.server"), row("found.example.net")); CHECK(nasked == 0, "%d asked on opening the page", nasked);
}
static void test_file(void) {   // proxy.txt, as before: used, once; then the phone's choice counts, until the file changes
    FILE *f = fopen("proxy.txt", "w"); fputs("https://my.instance/\r\n", f); fclose(f);
    start(); CHECK(!strcmp(s->texts[8], "my.instance"), "%s", s->texts[8]);
    to(2); settle(); desktop_event(PHONE_EV_ROW(0)); to(0); search("x"); settle(); CHECK(!strcmp(s->texts[8], "Automatic"), "the file took the choice back: %s", s->texts[8]);
    f = fopen("proxy.txt", "w"); fputs("http://192.168.1.20:3000", f); fclose(f);
    search("x"); CHECK(wait_text(0, "2 results") && !strcmp(s->texts[8], "192.168.1.20:3000") && hits("192.168.1.20") == 1, "%s", s->texts[8]);
    remove("proxy.txt");
}
static void test_back(void) {   // Back while the servers are still being asked: nothing plays, and the next pick does
    start(); search("cats"); wait_text(0, "2 results"); slow_ms = 150; sites[0].video = 500;
    desktop_event(PHONE_EV_ROW(0)); desktop_advance(10); usleep(30000); to(0); desktop_event(PHONE_EV_ROW(1)); desktop_advance(10);
    slow_ms = 0; sites[0].video = 200; CHECK(wait_text(5, "Playing") && !strcmp(s->texts[1], "Two") && players == 1, "%s, %s, %d players", s->texts[5], s->texts[1], players);
    to(0); settle(); slow_ms = 150; desktop_event(PHONE_EV_ROW(0)); desktop_advance(10); usleep(30000); to(0); slow_ms = 0; settle(); CHECK(players == 0 && s->page == 0, "%d players, page %d", players, s->page);
    // playback that breaks off: the retry asks another server first
    sites[1].video = 200; player_fails = 1; desktop_event(PHONE_EV_ROW(0)); CHECK(wait_text(5, "Stopped"), "%s", s->texts[5]);
    player_fails = 0; forget(); settle(); desktop_event(EV_FT_PLAYPAUSE); CHECK(wait_text(5, "Playing") && hits("ducks") == 1 && !hits("chocolate"), "%s: ducks %d, chocolate %d", s->texts[5], hits("ducks"), hits("chocolate"));
}
int main(int argc, char **argv) {
    snprintf(directory_text, sizeof directory_text, "[[\"closed.example.org\",{\"api\":false,\"type\":\"https\",\"uri\":\"https://closed.example.org\"}],[\"x.onion\",{\"api\":true,\"type\":\"onion\",\"uri\":\"http://x.onion\"}],"
             "[\"yt.chocolatemoo53.com\",{\"api\":true,\"type\":\"https\",\"uri\":\"https://yt.chocolatemoo53.com\"}],[\"new.example.org\",{\"stats\":{\"api\":false},\"api\":true,\"type\":\"https\",\"uri\":\"https://new.example.org\"}]]");
    static const struct { const char *name; void (*run)(void); } T[] = {{"automatic", test_automatic}, {"picker", test_picker}, {"kept", test_kept}, {"file", test_file}, {"back", test_back}};
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (argc > 1 && !strcmp(argv[1], T[i].name)) { T[i].run(); settle(); printf("%s: %d checks, %d failed\n", T[i].name, checks, fails); fflush(stdout); _exit(fails != 0); }
    printf("usage: test_app automatic|picker|kept|file|back\n"); return 2;
}
