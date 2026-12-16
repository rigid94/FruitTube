// PC test for parse.h: `make test` (cc with ASan / UBSan). Reads the saved answers in testdata/.
#include "parse.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) { printf("can't open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1); if (fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    b[n] = 0; fclose(f); return b;
}

int main(void) {
    struct video v[MAX_RESULTS]; int s[MAX_SEGS], e[MAX_SEGS];

    char *j = slurp("testdata/search.json"); int n = parse_results(j, v, MAX_RESULTS);
    CHECK(n == 20, "search: %d results", n);
    CHECK(!strcmp(v[0].id, "kVG-8_ww4hw"), "first id %s", v[0].id);
    CHECK(!strncmp(v[0].title, "World", 5) && strstr(v[0].title, "FUNNIEST Kid Test Answers!"), "first title %s", v[0].title);
    CHECK(!strcmp(v[0].author, "Stay Wild Reacts"), "first author %s", v[0].author);
    CHECK(v[0].seconds == 778, "first length %d", v[0].seconds);
    for (int i = 0; i < n; i++) CHECK(strlen(v[i].id) == 11 && v[i].title[0] && v[i].author[0], "row %d: %s / %s / %s", i, v[i].id, v[i].title, v[i].author);
    printf("search: %d results, first \"%s\" by %s (%d s)\n", n, v[0].title, v[0].author, v[0].seconds);
    free(j);

    j = slurp("testdata/trending.json"); n = parse_results(j, v, MAX_RESULTS);
    CHECK(n == 14, "trending: %d results", n);
    CHECK(!strcmp(v[0].id, "Dxi1CRQMQZo"), "trending first id %s", v[0].id);
    free(j);

    j = slurp("testdata/browser_check.html"); n = parse_results(j, v, MAX_RESULTS);
    CHECK(n == -1, "a web page read as %d results", n);
    free(j);

    j = slurp("testdata/segments.json"); n = parse_segments(j, s, e, MAX_SEGS);
    CHECK(n >= 3, "segments: %d", n);
    CHECK(s[0] == 99 && e[0] == 123, "first segment %d-%d", s[0], e[0]);
    for (int i = 1; i < n; i++) CHECK(s[i] >= s[i - 1] && e[i] > s[i], "segment %d out of order: %d-%d", i, s[i], e[i]);
    printf("segments: %d, first %d-%d s\n", n, s[0], e[0]);
    free(j);

    CHECK(parse_segments("Not Found", s, e, MAX_SEGS) == 0, "plain text read as segments");
    CHECK(parse_results("[]", v, MAX_RESULTS) == 0, "empty list");
    CHECK(parse_results("[{\"videoId\":\"abcdefghijk\",\"title\":\"cut short", v, MAX_RESULTS) == 0, "a cut-off answer");

    // title before videoId, a nested object with its own "title", escapes, a surrogate pair, an over-long title
    static char big[1200];
    snprintf(big, sizeof big, "[{\"type\":\"video\",\"title\":\"A \\\"quoted\\\" caf\\u00e9 \\ud83d\\ude00\\nline\",\"thumbs\":[{\"title\":\"wrong\",\"videoId\":\"WRONGWRONG1\"}],"
             "\"videoId\":\"abc-DEF_123\",\"author\":\"Some \\/ One\",\"lengthSeconds\":61},{\"title\":\"%0600d\",\"videoId\":\"zzzzzzzzzzz\",\"author\":\"x\"}]", 7);
    n = parse_results(big, v, MAX_RESULTS);
    CHECK(n == 2, "made-up list: %d", n);
    CHECK(!strcmp(v[0].id, "abc-DEF_123"), "nested id won: %s", v[0].id);
    CHECK(!strcmp(v[0].title, "A \"quoted\" caf\xc3\xa9 \xf0\x9f\x98\x80 line"), "escapes: %s", v[0].title);
    CHECK(!strcmp(v[0].author, "Some / One") && v[0].seconds == 61, "author %s, %d s", v[0].author, v[0].seconds);
    CHECK(strlen(v[1].title) < sizeof v[1].title && strlen(v[1].title) > 200, "long title kept %zu bytes", strlen(v[1].title));

    static struct streams st;
    j = slurp("testdata/video.json"); n = parse_streams(j, &st);
    CHECK(n == 0, "streams: %d", n);
    CHECK(st.video_itag == 133 && st.video_bytes == 19325165, "picture itag %d, %lld bytes", st.video_itag, st.video_bytes);
    CHECK(st.audio_itag == 140 && st.audio_bytes == 23075473, "sound itag %d, %lld bytes (the original track is 23075473)", st.audio_itag, st.audio_bytes);
    CHECK(!strncmp(st.video, "https://", 8) && strstr(st.video, "/videoplayback?") && strstr(st.video, "itag=133"), "picture url %.60s", st.video);
    CHECK(strstr(st.audio, "acont%3Doriginal") != NULL, "the sound isn't the original track");
    CHECK(st.seconds == 1426 && !st.live, "length %d, live %d", st.seconds, st.live);
    printf("streams: picture itag %d (%lld bytes, url %zu long), sound itag %d (%lld bytes), %d s\n", st.video_itag, st.video_bytes, strlen(st.video), st.audio_itag, st.audio_bytes, st.seconds);
    free(j);
    CHECK(parse_streams("[]", &st) == -1, "a list read as a video");
    CHECK(parse_streams("{\"liveNow\":true,\"lengthSeconds\":0,\"adaptiveFormats\":[]}", &st) == -2, "a live video");
    CHECK(parse_streams("{\"lengthSeconds\":5,\"adaptiveFormats\":[{\"itag\":\"251\",\"url\":\"https://x/y\",\"clen\":\"9\"}]}", &st) == -3, "no playable picture");

    // a live video: its HLS playlists
    static struct hls h; static struct hls_tail tv, ta; static char u[URL_MAX];
    j = slurp("testdata/live_master.m3u8"); n = parse_hls_master(j, &h);
    CHECK(n == 0 && h.height == 240, "master: %d, %d lines", n, h.height);
    CHECK(strstr(h.video, "/api/manifest/hls_playlist/") && strstr(h.video, "/itag/229/"), "picture playlist %.80s", h.video);
    CHECK(strstr(h.audio, "/api/manifest/hls_playlist/") && strstr(h.audio, "/itag/234/"), "sound playlist: the better of the two for 240 lines (234), got %.200s", strstr(h.audio, "/itag/") ? strstr(h.audio, "/itag/") : h.audio);
    printf("live master: %d lines, picture playlist %zu long, sound playlist %zu long\n", h.height, strlen(h.video), strlen(h.audio));
    free(j);
    j = slurp("testdata/live_video.m3u8"); n = parse_hls_media(j, &tv); free(j);
    CHECK(n == 0 && tv.sq == 2417854 && !tv.ended, "picture playlist: %d, sq %lld, ended %d", n, tv.sq, tv.ended);
    j = slurp("testdata/live_audio.m3u8"); n = parse_hls_media(j, &ta); free(j);
    CHECK(n == 0 && ta.sq == 2417855 && !ta.ended, "sound playlist: %d, sq %lld", n, ta.sq);
    CHECK(!segment_url(tv.url, 2417852, u, sizeof u) && strstr(u, "&sq=2417852&") && strlen(u) == strlen(tv.url) && strstr(u, "file=seg.ts"), "segment address %.60s", u);
    CHECK(!segment_url("https://x/videoplayback/id/a/sq/77/file/seg.ts", 1234, u, sizeof u) && !strcmp(u, "https://x/videoplayback/id/a/sq/1234/file/seg.ts"), "path-style segment address %s", u);
    CHECK(segment_url("https://x/videoplayback?nsq=5&q=sq", 1, u, sizeof u) == -1, "a number that isn't the segment's");
    CHECK(parse_hls_master("<html>", &h) == -1 && parse_hls_media("{}", &tv) == -1, "not playlists");
    CHECK(parse_hls_media("#EXTM3U\n#EXTINF:5,\nhttps://x/v?sq=9\n#EXT-X-ENDLIST\n", &tv) == 0 && tv.ended && tv.sq == 9, "an ended broadcast");
    j = slurp("testdata/live_video_info.json"); n = parse_streams(j, &st); free(j);
    CHECK(n == -2 && st.live && strstr(st.hls, "/api/manifest/hls_variant/"), "live video info: %d, live %d, hls %.60s", n, st.live, st.hls);
    printf("live: picture sq %lld, sound sq %lld\n", tv.sq, ta.sq);

    printf(fails ? "%d FAILED\n" : "all checks passed\n", fails);
    return fails != 0;
}
