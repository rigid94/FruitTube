// player.c - see player.h. One decode thread reads whichever stream is further behind, decodes it and queues the
// result: pictures already packed for the phone (BC7), sound already at 48 kHz stereo. The caller pulls sound at the
// rate it plays; that is the clock, and the picture follows it.
#include "player.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#define RATE 48000
#define VQ 64                       // pictures queued ahead (about 2 s at 30 a second, 4 MB)
#define AQ (RATE * 4)               // sound queued ahead, in frames (4 s)
#define PCM_MAX 16384                // sound frames one decoded piece can become
#define START_V 12                  // pictures and
#define START_A (RATE / 2)          // sound there must be before playback starts or goes on after running dry
#define CHUNK_FIRST (128 * 1024)    // bytes fetched at a time: less at first, so the start is quick
#define CHUNK (512 * 1024)
#define BOX_W 16                    // the shape of the box the square texture is stretched over on the phone
#define BOX_H 9

struct io { struct player_src s; int64_t pos, c_off; int c_len, fetched, live; uint8_t *chunk; player *p; double stamp; };   // stamp: a live sound stream's own start time (-1: it doesn't say)
struct stream { struct io io; AVIOContext *pb; AVFormatContext *ic; AVCodecContext *cc; int idx, eof, on; AVRational tb; };
struct vframe { double pts; uint8_t bc7[BC7_BYTES]; };

struct player {
    pthread_t thread; pthread_mutex_t mu; int quit, state; char err[160];
    struct stream v, a;
    double duration, base;          // base: the clock's value at the last start or seek
    int64_t out;                    // sound frames handed out since then: clock = base + out / RATE
    int buffering; double seek_to; int seek_req;
    struct vframe *vq; int v_head, v_count; double v_last; int shown;
    int16_t *aq; int a_head, a_count; double a_end;   // a_end: the time of the end of the queued sound
    // decode thread only
    struct SwsContext *sws; SwrContext *swr; AVFrame *frame; AVPacket *pkt; uint8_t *rgba; int16_t *pcm;
    int sw, sh, sfmt, ox, oy;     // the picture size the scaler was made for, and where the picture sits in the square
    double skip_to;                 // after a seek: drop what comes before this time
    // live: the streams carry the broadcast's clock; the first sound heard is time 0 and the pictures are placed by it
    int live, origin_set, v_anchored, v_seen; double origin, v_shift, v_prev;
    int swr_rate, swr_fmt, swr_ch;  // what the sound converter was made for
};

static void fail(player *p, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    pthread_mutex_lock(&p->mu);
    if (p->state != PLAYER_FAILED) { vsnprintf(p->err, sizeof p->err, fmt, ap); p->state = PLAYER_FAILED; }
    pthread_mutex_unlock(&p->mu);
    va_end(ap);
}

// ---- FFmpeg's reads: a window of the stream kept in memory, refilled from the caller's callback
static int io_fill(struct io *io) {   // the window that holds io->pos. 0, or an AVERROR
    if (io->pos >= io->c_off && io->pos < io->c_off + io->c_len) return 0;
    int got = -1;
    if (io->live) {
        for (int bad = 0; ; ) {   // in order, as it is broadcast: wait for what isn't there yet
            got = io->s.read(io->s.ctx, io->pos, io->chunk, CHUNK);
            if (got > 0) break;
            if (io->p->quit) return AVERROR_EXIT;
            if (got == PLAYER_READ_END) return AVERROR_EOF;
            if (got < 0 && ++bad >= 3) return AVERROR(EIO);
            usleep(got ? 300000 : 20000);
        }
    } else {
        int want = io->fetched ? CHUNK : CHUNK_FIRST; if (io->s.size - io->pos < want) want = (int)(io->s.size - io->pos);
        for (int tries = 0; tries < 3 && got <= 0 && !io->p->quit; tries++) got = io->s.read(io->s.ctx, io->pos, io->chunk, want);
        if (got <= 0) return AVERROR(EIO);
    }
    io->c_off = io->pos; io->c_len = got; io->fetched++;
    return 0;
}
static int io_read(void *opaque, uint8_t *buf, int len) {
    struct io *io = opaque;
    if (!io->live && io->pos >= io->s.size) return AVERROR_EOF;
    int e = io_fill(io); if (e) return e;
    int n = (int)(io->c_off + io->c_len - io->pos); if (n > len) n = len;
    memcpy(buf, io->chunk + (io->pos - io->c_off), (size_t)n); io->pos += n;
    return n;
}
static int64_t io_seek(void *opaque, int64_t off, int whence) {
    struct io *io = opaque;
    if (whence & AVSEEK_SIZE) return io->s.size;
    whence &= ~AVSEEK_FORCE;
    int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? io->pos + off : whence == SEEK_END ? io->s.size + off : -1;
    if (to < 0) return AVERROR(EINVAL);
    io->pos = to; return to;
}

// HLS sound without a container starts each piece with an ID3 tag holding its time on the broadcast's clock (a PRIV
// frame, "com.apple.streaming.transportStreamTimestamp", 33 bits of 90 kHz). Seconds, or -1.
static double id3_stamp(const uint8_t *b, int n) {
    static const char OWNER[] = "com.apple.streaming.transportStreamTimestamp";
    if (n < 10 || memcmp(b, "ID3", 3)) return -1;
    int size = (b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127), end = 10 + size < n ? 10 + size : n;
    for (int at = 10; at + 10 <= end; ) {
        int fs = b[3] >= 4 ? (b[at + 4] & 127) << 21 | (b[at + 5] & 127) << 14 | (b[at + 6] & 127) << 7 | (b[at + 7] & 127) : b[at + 4] << 24 | b[at + 5] << 16 | b[at + 6] << 8 | b[at + 7];
        const uint8_t *d = b + at + 10;
        if (fs <= 0 || at + 10 + fs > end) break;
        if (!memcmp(b + at, "PRIV", 4) && fs >= (int)sizeof OWNER + 8 && !memcmp(d, OWNER, sizeof OWNER)) {
            uint64_t t = 0; for (int i = 0; i < 8; i++) t = t << 8 | d[sizeof OWNER + i];
            return (double)(t & 0x1ffffffffULL) / 90000.0;
        }
        at += 10 + fs;
    }
    return -1;
}
static int open_stream(player *p, struct stream *st, const struct player_src *src, enum AVMediaType type, const char *what) {
    st->io.s = *src; st->io.p = p; st->io.c_len = 0; st->io.live = src->size < 0; st->io.stamp = -1; st->io.chunk = malloc(CHUNK);
    uint8_t *buf = av_malloc(32768);
    if (!st->io.chunk || !buf) { av_free(buf); fail(p, "out of memory"); return -1; }
    const char *format = "mov";
    if (st->io.live) {   // what kind of stream it is, from its first bytes
        int e = io_fill(&st->io); const uint8_t *b = st->io.chunk; int n = st->io.c_len;
        if (e) { av_free(buf); if (!p->quit) fail(p, e == AVERROR_EOF ? "the broadcast has ended" : "the live %s stream can't be read", what); return -1; }
        if (n > 3 && !memcmp(b, "ID3", 3)) { format = "aac"; st->io.stamp = id3_stamp(b, n); }
        else if (n > 188 && b[0] == 0x47 && b[188] == 0x47) format = "mpegts";
        else if (n > 2 && b[0] == 0xff && (b[1] & 0xf6) == 0xf0) format = "aac";
        else { av_free(buf); fail(p, "the live %s stream is in a format this player can't read", what); return -1; }
    }
    st->pb = avio_alloc_context(buf, 32768, 0, &st->io, io_read, NULL, st->io.live ? NULL : io_seek);
    st->ic = avformat_alloc_context();
    if (!st->pb || !st->ic) { fail(p, "out of memory"); return -1; }
    st->ic->pb = st->pb; st->ic->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (st->io.live) { st->pb->seekable = 0; st->ic->probesize = 160 * 1024; st->ic->max_analyze_duration = 2 * AV_TIME_BASE; }   // (little: reading on means waiting for the broadcast)
    int e = avformat_open_input(&st->ic, NULL, av_find_input_format(format), NULL);
    if (e >= 0 && st->io.live) e = avformat_find_stream_info(st->ic, NULL);
    if (e < 0) { char why[64]; av_strerror(e, why, sizeof why); if (!p->quit) fail(p, "the %s stream can't be read (%s)", what, why); return -1; }
    st->idx = -1;
    for (unsigned i = 0; i < st->ic->nb_streams; i++) if (st->ic->streams[i]->codecpar->codec_type == type) { st->idx = (int)i; break; }
    if (st->idx < 0) { fail(p, "no %s in the stream", what); return -1; }
    AVCodecParameters *par = st->ic->streams[st->idx]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(par->codec_id);
    if (!codec) { fail(p, "the %s is in a format this player has no decoder for (%s)", what, avcodec_get_name(par->codec_id)); return -1; }
    st->cc = avcodec_alloc_context3(codec);
    if (!st->cc || avcodec_parameters_to_context(st->cc, par) < 0) { fail(p, "out of memory"); return -1; }
    st->cc->thread_count = 1;
    if (avcodec_open2(st->cc, codec, NULL) < 0) { fail(p, "the %s decoder didn't start", what); return -1; }
    st->tb = st->ic->streams[st->idx]->time_base; st->on = 1;
    pthread_mutex_lock(&p->mu);
    AVStream *as = st->ic->streams[st->idx];
    if (!p->live && p->duration <= 0 && st->ic->duration > 0) p->duration = st->ic->duration / (double)AV_TIME_BASE;
    if (!p->live && p->duration <= 0 && as->duration > 0) p->duration = as->duration * av_q2d(as->time_base);
    pthread_mutex_unlock(&p->mu);
    return 0;
}
static void close_stream(struct stream *st) {
    if (st->cc) avcodec_free_context(&st->cc);
    if (st->ic) avformat_close_input(&st->ic);
    if (st->pb) { av_freep(&st->pb->buffer); avio_context_free(&st->pb); }
    free(st->io.chunk); st->io.chunk = NULL; st->on = 0;
}

// ---- one decoded picture -> the queue (waits for room)
static void queue_picture(player *p, AVFrame *f) {
    double pts = f->best_effort_timestamp == AV_NOPTS_VALUE ? p->v_last + 1.0 / 30 : f->best_effort_timestamp * av_q2d(p->v.tb);
    if (p->live) {   // from the broadcast's clock to ours; a jump in it (a splice, the 26-hour wrap) is carried on smoothly
        if (!p->origin_set) { p->origin = pts; p->origin_set = 1; }   // (a silent stream: the first picture is time 0)
        if (!p->v_anchored) { p->v_shift = pts - p->origin > 30 || pts - p->origin < -30 ? pts : p->origin; p->v_anchored = 1; }
        pts -= p->v_shift;
        if (p->v_seen && (pts < p->v_prev - 1 || pts > p->v_prev + 10)) { p->v_shift += pts - (p->v_prev + 1.0 / 30); pts = p->v_prev + 1.0 / 30; }
        p->v_prev = pts; p->v_seen = 1;
    }
    if (pts < p->skip_to - 0.001) { pthread_mutex_lock(&p->mu); p->v_last = pts; pthread_mutex_unlock(&p->mu); return; }
    if (!p->sws || p->sw != f->width || p->sh != f->height || p->sfmt != f->format) {
        // the picture whole inside the box: full width with bars above and below, or full height with bars at the sides
        double ar = f->width / (double)f->height;
        if (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0) ar *= av_q2d(f->sample_aspect_ratio);
        double box = BOX_W / (double)BOX_H; int dw = BC7_SIDE, dh = BC7_SIDE;
        if (ar > box) dh = (int)(BC7_SIDE * box / ar + 0.5); else dw = (int)(BC7_SIDE * ar / box + 0.5);
        dw = (dw + 3) & ~3; dh = (dh + 3) & ~3; if (dw < 4) dw = 4; if (dh < 4) dh = 4; if (dw > BC7_SIDE) dw = BC7_SIDE; if (dh > BC7_SIDE) dh = BC7_SIDE;
        sws_freeContext(p->sws);
        p->sws = sws_getContext(f->width, f->height, f->format, dw, dh, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
        if (!p->sws) { fail(p, "the picture can't be scaled"); return; }
        p->sw = f->width; p->sh = f->height; p->sfmt = f->format;
        memset(p->rgba, 0, BC7_SIDE * BC7_SIDE * 4);
        for (int i = 3; i < BC7_SIDE * BC7_SIDE * 4; i += 4) p->rgba[i] = 255;
        p->ox = (BC7_SIDE - dw) / 2; p->oy = (BC7_SIDE - dh) / 2;
    }
    uint8_t *dst[4] = {p->rgba + (p->oy * BC7_SIDE + p->ox) * 4, NULL, NULL, NULL}; int stride[4] = {BC7_SIDE * 4, 0, 0, 0};
    sws_scale(p->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, stride);
    for (;;) {
        pthread_mutex_lock(&p->mu);
        if (p->quit || p->seek_req) { pthread_mutex_unlock(&p->mu); return; }
        if (p->v_count < VQ) break;
        pthread_mutex_unlock(&p->mu); usleep(4000);
    }
    struct vframe *slot = &p->vq[(p->v_head + p->v_count) % VQ];   // (only this thread adds: packing outside the lock)
    pthread_mutex_unlock(&p->mu);
    bc7_pack(p->rgba, BC7_SIDE * 4, slot->bc7); slot->pts = pts;
    pthread_mutex_lock(&p->mu);
    if (!p->seek_req) { p->v_count++; p->v_last = pts; }
    pthread_mutex_unlock(&p->mu);
}

// ---- one decoded piece of sound -> the queue (waits for room)
static void queue_sound(player *p, AVFrame *f) {
    double pts = f->best_effort_timestamp == AV_NOPTS_VALUE ? -1 : f->best_effort_timestamp * av_q2d(p->a.tb);
    if (pts >= 0 && pts + f->nb_samples / (double)f->sample_rate < p->skip_to) return;
    if (p->live && !p->origin_set) { p->origin = (p->a.io.stamp >= 0 ? p->a.io.stamp : 0) + (pts > 0 ? pts : 0); p->origin_set = 1; }
    if (p->swr && (p->swr_rate != f->sample_rate || p->swr_fmt != f->format || p->swr_ch != f->ch_layout.nb_channels)) swr_free(&p->swr);   // (HE-AAC can widen after its first piece)
    if (!p->swr) {
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&p->swr, &stereo, AV_SAMPLE_FMT_S16, RATE, &f->ch_layout, f->format, f->sample_rate, 0, NULL) < 0 || swr_init(p->swr) < 0) {
            fail(p, "the sound can't be converted"); return;
        }
        p->swr_rate = f->sample_rate; p->swr_fmt = f->format; p->swr_ch = f->ch_layout.nb_channels;
    }
    int16_t *out = p->pcm; uint8_t *o[1] = {(uint8_t *)out};
    int n = swr_convert(p->swr, o, PCM_MAX, (const uint8_t **)f->extended_data, f->nb_samples);
    for (int done = 0; done < n; ) {
        pthread_mutex_lock(&p->mu);
        if (p->quit || p->seek_req) { pthread_mutex_unlock(&p->mu); return; }
        int room = AQ - p->a_count;
        if (room > 0) {
            int k = n - done < room ? n - done : room, at = (p->a_head + p->a_count) % AQ, first = k < AQ - at ? k : AQ - at;
            memcpy(p->aq + at * 2, out + done * 2, (size_t)first * 4); memcpy(p->aq, out + (done + first) * 2, (size_t)(k - first) * 4);
            p->a_count += k; p->a_end += k / (double)RATE; done += k;
        }
        pthread_mutex_unlock(&p->mu);
        if (done < n) usleep(4000);
    }
}

// Read and decode one packet of a stream. 0: fine, 1: the stream ended.
static int pump(player *p, struct stream *st, void (*put)(player *, AVFrame *)) {
    int e = av_read_frame(st->ic, p->pkt);
    if (e < 0) {
        if (e != AVERROR_EOF && e != AVERROR_EXIT && !p->quit) { char why[64]; av_strerror(e, why, sizeof why); fail(p, "reading stopped: %s", why); return 1; }
        avcodec_send_packet(st->cc, NULL);   // the decoder's last pictures
    } else {
        if (p->pkt->stream_index == st->idx) avcodec_send_packet(st->cc, p->pkt);
        av_packet_unref(p->pkt);
    }
    while (avcodec_receive_frame(st->cc, p->frame) >= 0) { put(p, p->frame); av_frame_unref(p->frame); }
    return e < 0;
}

static void do_seek(player *p, double to) {
    struct stream *ss[2] = {&p->v, &p->a};
    for (int i = 0; i < 2; i++) if (ss[i]->on) {
        int64_t ts = (int64_t)(to / av_q2d(ss[i]->tb));
        if (av_seek_frame(ss[i]->ic, ss[i]->idx, ts, AVSEEK_FLAG_BACKWARD) < 0) av_seek_frame(ss[i]->ic, ss[i]->idx, ts, AVSEEK_FLAG_ANY);
        avcodec_flush_buffers(ss[i]->cc); ss[i]->eof = 0;
    }
    if (p->swr) swr_free(&p->swr);
    p->skip_to = to;
}

static void *decode_thread(void *arg) {
    player *p = arg;
    // (live: the sound first, its start is the time the pictures are placed by)
    if (p->live && p->a.io.s.read && open_stream(p, &p->a, &p->a.io.s, AVMEDIA_TYPE_AUDIO, "sound")) return NULL;
    if (open_stream(p, &p->v, &p->v.io.s, AVMEDIA_TYPE_VIDEO, "picture")) return NULL;
    if (!p->live && p->a.io.s.read && open_stream(p, &p->a, &p->a.io.s, AVMEDIA_TYPE_AUDIO, "sound")) return NULL;
    for (;;) {
        pthread_mutex_lock(&p->mu);
        if (p->quit || p->state == PLAYER_FAILED) { pthread_mutex_unlock(&p->mu); break; }
        if (p->seek_req) {
            double to = p->seek_to; pthread_mutex_unlock(&p->mu);
            do_seek(p, to);
            pthread_mutex_lock(&p->mu);
            p->v_head = p->v_count = p->a_head = p->a_count = 0; p->base = to; p->out = 0; p->a_end = p->v_last = to;
            p->buffering = 1; p->shown = 0; if (p->seek_to == to) p->seek_req = 0;
            if (p->state == PLAYER_ENDED) p->state = PLAYER_PLAYING;
            pthread_mutex_unlock(&p->mu);
            continue;
        }
        double clock = p->base + p->out / (double)RATE;
        double va = p->v.eof ? 1e18 : p->v_last - clock, aa = !p->a.on || p->a.eof ? 1e18 : p->a_end - clock;
        int v_full = p->v_count >= VQ, a_full = p->a_count > AQ - RATE;
        if (p->state == PLAYER_LOADING) p->state = PLAYER_PLAYING, p->buffering = 1;
        pthread_mutex_unlock(&p->mu);
        if (p->live && p->a.on && !p->origin_set && aa < 1e17) { if (pump(p, &p->a, queue_sound)) { pthread_mutex_lock(&p->mu); p->a.eof = 1; pthread_mutex_unlock(&p->mu); } }   // (the sound's start first)
        else if (va <= aa && !v_full) { if (pump(p, &p->v, queue_picture)) { pthread_mutex_lock(&p->mu); p->v.eof = 1; pthread_mutex_unlock(&p->mu); } }
        else if (aa < 1e17 && !a_full) { if (pump(p, &p->a, queue_sound)) { pthread_mutex_lock(&p->mu); p->a.eof = 1; pthread_mutex_unlock(&p->mu); } }
        else if (va < 1e17 && !v_full) { if (pump(p, &p->v, queue_picture)) { pthread_mutex_lock(&p->mu); p->v.eof = 1; pthread_mutex_unlock(&p->mu); } }
        else usleep(5000);   // both queues full, or both streams at their end: wait for the caller (or a seek)
    }
    return NULL;
}

player *player_open(const struct player_src *video, const struct player_src *audio, double seconds) {
    player *p = calloc(1, sizeof *p); if (!p) return NULL;
    av_log_set_level(AV_LOG_ERROR);
    p->vq = malloc(sizeof *p->vq * VQ); p->aq = malloc(sizeof(int16_t) * 2 * AQ); p->rgba = malloc(BC7_SIDE * BC7_SIDE * 4); p->pcm = malloc(sizeof(int16_t) * 2 * PCM_MAX);
    p->frame = av_frame_alloc(); p->pkt = av_packet_alloc();
    pthread_mutex_init(&p->mu, NULL);
    p->v.io.s = *video; if (audio) p->a.io.s = *audio;
    p->live = video->size < 0; p->duration = p->live ? 0 : seconds; p->state = PLAYER_LOADING; p->buffering = 1;
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 4 << 20);
    if (!p->vq || !p->aq || !p->rgba || !p->pcm || !p->frame || !p->pkt || pthread_create(&p->thread, &at, decode_thread, p)) {
        pthread_attr_destroy(&at); free(p->vq); free(p->aq); free(p->rgba); free(p->pcm); av_frame_free(&p->frame); av_packet_free(&p->pkt); free(p); return NULL;
    }
    pthread_attr_destroy(&at);
    return p;
}
void player_close(player *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mu); p->quit = 1; pthread_mutex_unlock(&p->mu);
    pthread_join(p->thread, NULL);
    close_stream(&p->v); close_stream(&p->a);
    sws_freeContext(p->sws); if (p->swr) swr_free(&p->swr);
    av_frame_free(&p->frame); av_packet_free(&p->pkt);
    free(p->vq); free(p->aq); free(p->rgba); free(p->pcm); pthread_mutex_destroy(&p->mu); free(p);
}
int player_live(player *p) { return p->live; }
int player_state(player *p) { pthread_mutex_lock(&p->mu); int s = p->state; pthread_mutex_unlock(&p->mu); return s; }
const char *player_error(player *p) { return p->err; }
double player_duration(player *p) { pthread_mutex_lock(&p->mu); double d = p->duration; pthread_mutex_unlock(&p->mu); return d; }
double player_clock(player *p) { pthread_mutex_lock(&p->mu); double c = p->seek_req ? p->seek_to : p->base + p->out / (double)RATE; pthread_mutex_unlock(&p->mu); return c; }
int player_buffering(player *p) { pthread_mutex_lock(&p->mu); int b = p->state == PLAYER_LOADING || (p->state == PLAYER_PLAYING && (p->buffering || p->seek_req)); pthread_mutex_unlock(&p->mu); return b; }
void player_seek(player *p, double seconds) {
    pthread_mutex_lock(&p->mu);
    if (p->duration > 0 && seconds > p->duration - 1) seconds = p->duration - 1;
    if (seconds < 0) seconds = 0;
    if (!p->live && p->state != PLAYER_FAILED && p->state != PLAYER_LOADING) { p->seek_to = seconds; p->seek_req = 1; }
    pthread_mutex_unlock(&p->mu);
}

int player_audio(player *p, int16_t *pcm, int frames) {
    int ok = 0;
    pthread_mutex_lock(&p->mu);
    if (p->state == PLAYER_PLAYING && !p->seek_req && frames > 0) {
        int v_done = p->v.eof, a_done = !p->a.on || p->a.eof;   // nothing more will be queued
        if (v_done && !p->v_count && a_done && !p->a_count) p->state = PLAYER_ENDED;
        else {
            int v_ok = v_done || p->v_count > 0, a_ok = a_done || p->a_count >= frames;
            if (p->buffering && (v_done || p->v_count >= START_V) && (a_done || p->a_count >= START_A)) p->buffering = 0;
            if (!p->buffering && !(v_ok && a_ok)) p->buffering = 1;   // ran dry: wait until there is a little ahead again
            if (!p->buffering) {
                int k = p->a_count < frames ? p->a_count : frames, first = k < AQ - p->a_head ? k : AQ - p->a_head;
                memcpy(pcm, p->aq + p->a_head * 2, (size_t)first * 4); memcpy(pcm + first * 2, p->aq, (size_t)(k - first) * 4);
                memset(pcm + k * 2, 0, (size_t)(frames - k) * 4);   // (past the sound's end: silence while the picture finishes)
                p->a_head = (p->a_head + k) % AQ; p->a_count -= k; p->out += frames; ok = frames;
            }
        }
    }
    pthread_mutex_unlock(&p->mu);
    return ok;
}
int player_frame(player *p, uint8_t *out) {
    int got = 0;
    pthread_mutex_lock(&p->mu);
    if (p->state == PLAYER_PLAYING && !p->seek_req) {
        double clock = p->base + p->out / (double)RATE + 0.010;
        int take = -1;
        while (p->v_count > 0 && p->vq[p->v_head].pts <= clock) { take = p->v_head; p->v_head = (p->v_head + 1) % VQ; p->v_count--; }
        if (take < 0 && !p->shown && p->v_count > 0) take = p->v_head;   // the first picture at once (a still while it buffers)
        if (take >= 0) { memcpy(out, p->vq[take].bc7, BC7_BYTES); p->shown = 1; got = 1; }
    }
    pthread_mutex_unlock(&p->mu);
    return got;
}
