// PC test for video/player.c and video/bc7.c: plays build/testmedia/video.mp4 + audio.m4a (fetch them first: see
// README) as the phone would, as fast as the decoder allows, and checks what came out. Writes a few pictures
// (build/testmedia/frame_*.ppm, unpacked from the BC7 the phone would get) and the sound (out.wav) to look at and hear.
// `make test-player` (cc with ASan / UBSan).
#include "video/player.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct file { FILE *f; long reads, bytes; };
static int file_read(void *ctx, int64_t off, uint8_t *buf, int len) {
    struct file *s = ctx; s->reads++;
    if (fseek(s->f, (long)off, SEEK_SET)) return -1;
    int n = (int)fread(buf, 1, (size_t)len, s->f); s->bytes += n;
    return n > 0 ? n : -1;
}
static int open_file(struct file *s, struct player_src *src, const char *path) {
    s->f = fopen(path, "rb"); if (!s->f) { printf("can't open %s\n", path); return -1; }
    fseek(s->f, 0, SEEK_END); src->size = ftell(s->f); src->read = file_read; src->ctx = s; return 0;
}
static void save_ppm(const char *path, const uint8_t *bc7) {
    static uint8_t rgb[BC7_SIDE * BC7_SIDE * 3]; bc7_unpack(bc7, rgb);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", BC7_SIDE, BC7_SIDE); fwrite(rgb, 1, sizeof rgb, f); fclose(f);
}
static void wav_header(FILE *f, uint32_t frames) {
    uint32_t n = frames * 4, v; uint16_t s;
    fwrite("RIFF", 1, 4, f); v = 36 + n; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f); v = 48000; fwrite(&v, 4, 1, f); v = 48000 * 4; fwrite(&v, 4, 1, f);
    s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&n, 4, 1, f);
}

// the packer against its own unpacker on a made-up picture: smooth color, an edge, noise
static void test_bc7(void) {
    static uint8_t rgba[BC7_SIDE * BC7_SIDE * 4], bc[BC7_BYTES], back[BC7_SIDE * BC7_SIDE * 3];
    unsigned seed = 1;
    for (int y = 0; y < BC7_SIDE; y++) for (int x = 0; x < BC7_SIDE; x++) {
        uint8_t *p = rgba + (y * BC7_SIDE + x) * 4; seed = seed * 1103515245u + 12345u;
        int noise = y > 200 ? (int)(seed >> 16 & 31) : 0;
        p[0] = (uint8_t)(x < 128 ? x * 2 : 255 - noise); p[1] = (uint8_t)(y + noise > 255 ? 255 : y + noise); p[2] = (uint8_t)((x / 32 + y / 32) % 2 ? 220 : 30); p[3] = 255;
    }
    bc7_pack(rgba, BC7_SIDE * 4, bc); bc7_unpack(bc, back);
    double se = 0;
    for (int i = 0; i < BC7_SIDE * BC7_SIDE; i++) for (int c = 0; c < 3; c++) { double d = rgba[i * 4 + c] - back[i * 3 + c]; se += d * d; }
    double psnr = 10 * log10(255.0 * 255.0 / (se / (BC7_SIDE * BC7_SIDE * 3)));
    printf("bc7: %.1f dB on the made-up picture\n", psnr);
    CHECK(psnr > 30, "bc7 quality %.1f dB", psnr);
    for (int i = 0; i < BC7_BYTES; i += 16) if ((bc[i] & 0x7f) != 0x40) { CHECK(0, "block %d is not mode 6", i / 16); break; }
}

// ---- a live stream from saved pieces (build/testmedia/live/v0.ts .. and a0.aac ..): in order, with "nothing yet" now and then
struct pieces { const char *fmt; int next, count, waits, served; FILE *f; };
static int piece_read(void *ctx, int64_t off, uint8_t *buf, int len) {
    struct pieces *s = ctx; (void)off;
    for (;;) {
        if (!s->f) {
            if (s->next >= s->count) return PLAYER_READ_END;
            if (s->waits++ % 3 == 1) { usleep(2000); return 0; }   // not broadcast yet
            char path[96]; snprintf(path, sizeof path, s->fmt, s->next++); s->f = fopen(path, "rb"); if (!s->f) return -1;
        }
        int n = (int)fread(buf, 1, (size_t)(len > 30000 ? 30000 : len), s->f);
        if (n > 0) { s->served += n; return n; }
        fclose(s->f); s->f = NULL;
    }
}
static void test_live(void) {
    struct pieces pv = {"build/testmedia/live/v%d.ts", 0, 8}, pa = {"build/testmedia/live/a%d.aac", 0, 8};
    FILE *probe = fopen("build/testmedia/live/v0.ts", "rb"); if (!probe) { printf("live: no saved pieces (build/testmedia/live), skipped\n"); return; } fclose(probe);
    struct player_src sv = {piece_read, &pv, -1}, sa = {piece_read, &pa, -1};
    player *p = player_open(&sv, &sa, 0); CHECK(p != NULL, "player_open live"); if (!p) return;
    static uint8_t bc[BC7_BYTES]; static int16_t pcm[192 * 2];
    long frames = 0, pictures = 0, loud = 0, waits = 0; double peak_gap = 0, last_pic = -1, first_pic = -1; int saved = 0;
    FILE *wav = fopen("build/testmedia/live.wav", "wb"); wav_header(wav, 0);
    for (;;) {
        int st = player_state(p);
        if (st == PLAYER_FAILED) { CHECK(0, "live player failed: %s", player_error(p)); break; }
        if (st == PLAYER_ENDED) break;
        int n = player_audio(p, pcm, 192);
        if (!n) { usleep(1000); if (++waits > 60000) { CHECK(0, "live stuck at %.2f s", player_clock(p)); break; } continue; }
        waits = 0; frames += n; fwrite(pcm, 4, (size_t)n, wav);
        for (int i = 0; i < n * 2; i++) if (pcm[i] > 1000 || pcm[i] < -1000) { loud++; break; }
        double clock = player_clock(p);
        if (player_frame(p, bc)) {
            pictures++; if (first_pic < 0) first_pic = clock;
            if (last_pic >= 0 && clock - last_pic > peak_gap) peak_gap = clock - last_pic;
            last_pic = clock;
            if ((saved == 0 && clock > 1) || (saved == 1 && clock > 12) || (saved == 2 && clock > 30)) { char name[64]; snprintf(name, sizeof name, "build/testmedia/live_%d.ppm", saved++); save_ppm(name, bc); }
        }
    }
    double end = player_clock(p);
    printf("live: played %.2f s from 8 pieces of 5 s: %ld pictures (first at %.2f s, longest gap %.0f ms), %.1f s of sound (%ld loud pieces), live %d, length %.0f, read %d + %d bytes\n",
           end, pictures, first_pic, peak_gap * 1000, frames / 48000.0, loud, player_live(p), player_duration(p), pv.served, pa.served);
    CHECK(player_live(p) && player_duration(p) == 0, "not reported as live");
    CHECK(end > 38.5 && end < 41, "live played %.2f s, not about 40", end);
    CHECK(pictures > 30 * 38 * 0.9, "live pictures: %ld", pictures);
    CHECK(first_pic >= 0 && first_pic < 0.5, "the first live picture came at %.2f s", first_pic);
    CHECK(peak_gap < 0.2, "a gap of %.0f ms between live pictures", peak_gap * 1000);
    CHECK(loud > 100, "the live sound is silent");
    player_seek(p, 5); CHECK(player_clock(p) > 38, "a live video was seeked");
    fseek(wav, 0, SEEK_SET); wav_header(wav, (uint32_t)frames); fclose(wav);
    player_close(p);
}

int main(void) {
    test_bc7();
    test_live();
    struct file fv = {0}, fa = {0}; struct player_src sv, sa;
    if (open_file(&fv, &sv, "build/testmedia/video.mp4") || open_file(&fa, &sa, "build/testmedia/audio.m4a")) return 2;
    player *p = player_open(&sv, &sa, 0);
    CHECK(p != NULL, "player_open"); if (!p) return 1;

    FILE *wav = fopen("build/testmedia/out.wav", "wb"); wav_header(wav, 0);
    static uint8_t bc[BC7_BYTES]; static int16_t pcm[192 * 2];
    long frames = 0, pictures = 0, waits = 0, stalls = 0, loud = 0; int was_buffering = 1, saved = 0, sought = 0; double last_clock = 0, peak_gap = 0, last_pic_clock = -1;
    for (;;) {
        int st = player_state(p);
        if (st == PLAYER_FAILED) { CHECK(0, "player failed: %s", player_error(p)); break; }
        if (st == PLAYER_ENDED) break;
        int n = player_audio(p, pcm, 192);   // 4 ms of sound, as one fast tick on the phone asks for
        if (!n) { if (!was_buffering && st == PLAYER_PLAYING) { stalls++; was_buffering = 1; } usleep(1000); if (++waits > 60000) { CHECK(0, "stuck at %.2f s", player_clock(p)); break; } continue; }
        was_buffering = 0; waits = 0; frames += n; fwrite(pcm, 4, (size_t)n, wav);
        for (int i = 0; i < n * 2; i++) if (pcm[i] > 2000 || pcm[i] < -2000) { loud++; break; }
        double clock = player_clock(p);
        CHECK(clock >= last_clock - 1e-6 || sought == 1, "the clock went back: %.3f -> %.3f", last_clock, clock); if (sought == 1) sought = 2;
        last_clock = clock;
        if (player_frame(p, bc)) {
            pictures++;
            if (last_pic_clock >= 0 && clock - last_pic_clock > peak_gap && sought != 2) peak_gap = clock - last_pic_clock;
            if (sought == 2) sought = 3;
            last_pic_clock = clock;
            if ((saved == 0 && clock > 2) || (saved == 1 && clock > 10.5) || (saved == 2 && clock > 50)) { char name[64]; snprintf(name, sizeof name, "build/testmedia/frame_%d.ppm", saved++); save_ppm(name, bc); printf("saved %s at %.2f s\n", name, clock); }
        }
        if (!sought && clock > 12) {   // jump ahead once, as a SponsorBlock skip does
            player_seek(p, 45); sought = 1;
            for (int i = 0; i < 5000 && player_buffering(p); i++) usleep(1000);
            double c = player_clock(p); printf("seek 12 -> 45: the clock says %.2f s\n", c);
            CHECK(c >= 44.9 && c < 46, "after the seek the clock is %.2f", c);
        }
    }
    double dur = player_duration(p), end = player_clock(p);
    printf("played to %.2f s of %.2f s: %ld pictures, %.1f s of sound (%ld of its 4 ms pieces loud), %ld stalls, longest gap between pictures %.0f ms\n",
           end, dur, pictures, frames / 48000.0, loud, stalls, peak_gap * 1000);
    printf("reads: picture %ld (%ld bytes), sound %ld (%ld bytes)\n", fv.reads, fv.bytes, fa.reads, fa.bytes);
    if (dur <= 0) { printf("the streams don't say how long they are: the app passes the length the proxy gives\n"); dur = 63.1; }
    CHECK(dur > 60 && dur < 66, "duration %.2f", dur);
    CHECK(end > dur - 1.5, "stopped early at %.2f of %.2f", end, dur);
    CHECK(pictures > 25 * (12 + (dur - 45)) * 0.8, "too few pictures: %ld", pictures);
    CHECK(peak_gap < 0.2, "a gap of %.0f ms between pictures", peak_gap * 1000);
    CHECK(loud > 5, "the sound is silent");
    CHECK(saved == 3, "pictures saved: %d", saved);
    fseek(wav, 0, SEEK_SET); wav_header(wav, (uint32_t)frames); fclose(wav);
    player_close(p); fclose(fv.f); fclose(fa.f);
    printf(fails ? "%d FAILED\n" : "all checks passed\n", fails);
    return fails != 0;
}
