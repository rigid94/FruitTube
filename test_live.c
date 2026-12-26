// PC check of the whole app on the real servers: `make live [LIVE=<part>]`. The app, its player and FFmpeg are the real
// ones; the network is the curl program under the app's own name, and the phone is FruitBasket's desktop phone.
// Parts: list (search, Trending), video (plays a few seconds), dead (the first server is replaced by one that doesn't
// exist), check (the Server page's check), broadcast (a live one, a few seconds).
#include <fcntl.h>
#include <pthread.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "phone_desktop.h"
#include "app_gen.h"
#include "net.h"
#include "servers.h"

char net_why[96];
// curl, without a shell: the body into *out, its last line the status and the address it ended at.
static int curl(const char *url, const char *range, int follow, int quiet, uint8_t **out, size_t *n, char *end, size_t cap, long long *total) {
    int p[2]; if (pipe(p)) return NET_ESETUP;
    char q[16]; snprintf(q, sizeof q, "%d", quiet);
    pid_t pid = fork();
    if (!pid) {
        dup2(p[1], 1); close(p[0]); close(p[1]); int z = open("/dev/null", O_WRONLY); dup2(z, 2);
        const char *a[24]; int k = 0; a[k++] = "curl"; a[k++] = "-s"; a[k++] = "--connect-timeout"; a[k++] = "8"; a[k++] = "-m"; a[k++] = q; a[k++] = "-A"; a[k++] = "FruitTube/" NET_AGENT;
        if (follow) a[k++] = "-L";
        if (range) { a[k++] = "-r"; a[k++] = range; }
        a[k++] = "-w"; a[k++] = "\n%{http_code} %header{content-range}|%{url_effective}"; a[k++] = "--"; a[k++] = url; a[k] = NULL;
        execvp("curl", (char *const *)a); _exit(127);
    }
    close(p[1]); size_t len = 0, c = 1 << 16; uint8_t *b = malloc(c + 1);
    for (ssize_t r; (r = read(p[0], b + len, c - len)) > 0; ) { len += (size_t)r; if (len == c) b = realloc(b, (c *= 2) + 1); }
    close(p[0]); int st; waitpid(pid, &st, 0); b[len] = 0;
    size_t cut = len; while (cut && b[cut] != '\n') cut--;
    int status = atoi((char *)b + cut + 1); char *bar = strrchr((char *)b + cut, '|'), *sl = strchr((char *)b + cut + 1, '/');
    if (end && bar) snprintf(end, cap, "%s", bar + 1);
    if (total) *total = sl && bar && sl < bar ? atoll(sl + 1) : -1;
    b[cut] = 0; *out = b; *n = cut;
    if (!status || !WIFEXITED(st) || WEXITSTATUS(st)) { snprintf(net_why, sizeof net_why, "curl %d", WEXITSTATUS(st)); free(b); *out = NULL; return NET_ECONNECT; }
    return status;
}
static int get(const char *url, uint8_t **out, size_t *n, int quiet) { int r = curl(url, NULL, 1, quiet, out, n, NULL, 0, NULL); if (r == 200) return 0; free(*out); *out = NULL; return r; }
int net_get(const char *url, uint8_t **out, size_t *n, size_t max, volatile uint32_t *got) { return get(url, out, n, 30); }
int net_ask(const char *url, uint8_t **out, size_t *n, size_t max) { return get(url, out, n, 12); }
int net_get_range(const char *url, int64_t off, int len, uint8_t *out) {
    char range[64]; snprintf(range, sizeof range, "%lld-%lld", (long long)off, (long long)off + len - 1);
    uint8_t *b = NULL; size_t n = 0; int r = curl(url, range, 1, 30, &b, &n, NULL, 0, NULL);
    if (r == 206 && n <= (size_t)len) memcpy(out, b, n);
    free(b); return r == 206 ? (int)n : r > 0 ? -r : r;
}
int net_resolve(const char *url, char *out, size_t cap, long long *total) { uint8_t *b = NULL; size_t n; int r = curl(url, "0-0", 1, 12, &b, &n, out, cap, total); free(b); return r == 200 || r == 206 ? 0 : r > 0 ? -r : r; }

static const struct desktop_screen *s; static int fails;
#define CHECK(c, what) do { int ok_ = (c); fails += !ok_; printf("%s %s: %s\n", ok_ ? "ok  " : "FAIL", part, what); } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static int wait_text(int t, const char *what, double sec) { for (double a = now(); now() - a < sec; usleep(16000)) { desktop_advance(16); if (strstr(s->texts[t], what)) return 1; } return 0; }
int main(int argc, char **argv) {
    const char *part = argc > 1 ? argv[1] : ""; char line[700];
    s = desktop_screen(); desktop_caps(PH_CAP_EXT | PH_CAP_ROWS | PH_CAP_SHOWN | PH_CAP_LIVE_PAGE | PH_CAP_LIVE_VISIBLE); desktop_start(); desktop_phone(1, 1, 1); desktop_advance(2000);
    if (!strcmp(part, "list")) {
        desktop_event(EV_FT_SEARCH); desktop_keyboard_finish(PHONE_TEXT_OK, "big buck bunny"); int ok = wait_text(0, " results", 40);
        snprintf(line, sizeof line, "search: %s First: %s", s->texts[0], s->rows[0].title); CHECK(ok, line);
        desktop_event(EV_FT_TRENDING); wait_text(0, "Loading", 1); ok = wait_text(0, " results", 40); snprintf(line, sizeof line, "Trending: %s First: %s", s->texts[0], s->rows[0].title); CHECK(ok, line);
    } else if (!strcmp(part, "check")) {
        phone_page(2); desktop_advance(16); int ok = wait_text(9, "Done", 55); desktop_advance(16); CHECK(ok, "servers checked");
        for (int i = 0; i < s->row_count; i++) printf("       %s - %s\n", s->rows[i].title, s->rows[i].subtitle);
    } else if (!strcmp(part, "broadcast")) {
        desktop_phone(1, 0, 0); desktop_trigger("probelive"); int ok = wait_text(6, "LIVE  0:06", 55); snprintf(line, sizeof line, "live: %s, %s", s->texts[6], s->texts[4]); CHECK(ok, line);
    } else {   // video, dead
        desktop_event(EV_FT_SEARCH); desktop_keyboard_finish(PHONE_TEXT_OK, "me at the zoo"); double t = now(); int ok = wait_text(0, " results", 40);
        snprintf(line, sizeof line, "search after %.1f s: %s", now() - t, s->texts[0]); CHECK(ok, line);
        desktop_event(PHONE_EV_ROW(0)); t = now(); ok = wait_text(5, "Playing", 45); snprintf(line, sizeof line, "\"%s\" %s after %.1f s. %s", s->texts[1], s->texts[5], now() - t, s->texts[4]); CHECK(ok, line);
        ok = wait_text(6, "0:06", 25); snprintf(line, sizeof line, "played to %s, a picture on the phone: %s", s->texts[6], s->pictures[0].data ? "yes" : "no"); CHECK(ok && s->pictures[0].data, line);
    }
    fflush(stdout); _exit(fails != 0);
}
