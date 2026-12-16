// player.h - plays one video: a picture stream (H.264) and a sound stream (AAC), each read through a callback
// (finished videos: two MP4 files read at any offset; live ones: MPEG-TS and AAC read in order as they are broadcast), decoded on a thread of its own (FFmpeg), and handed out as 256 x 256 BC7 frames and 48 kHz stereo sound
// that the caller shows and plays at its own pace. Nothing here knows the phone or the network: test_player.c runs it
// on a PC from files.
#pragma once
#include <stdint.h>
#include "bc7.h"

// Read up to len bytes at offset off. Returns the bytes read (> 0), or < 0 when they can't be had.
typedef int (*player_read_fn)(void *ctx, int64_t off, uint8_t *buf, int len);
struct player_src { player_read_fn read; void *ctx; int64_t size; };   // size: the stream's length in bytes
// A live stream: size < 0. read() is then asked for the bytes in order (off grows by what it returned) and may also
// return 0: nothing yet (it is asked again, so it should wait a little itself), or PLAYER_READ_END: the broadcast ended.
// A live video has no length and can't be seeked. If only one of the two streams is live, the player fails.
#define PLAYER_READ_END (-1000)

enum { PLAYER_LOADING, PLAYER_PLAYING, PLAYER_ENDED, PLAYER_FAILED };
typedef struct player player;

// audio may be NULL (a silent picture). seconds: the length to report when the file doesn't say (0: unknown).
player *player_open(const struct player_src *video, const struct player_src *audio, double seconds);
void player_close(player *p);
int player_state(player *p);
const char *player_error(player *p);        // why it failed ("" otherwise)
double player_duration(player *p);          // seconds (0: unknown)
double player_clock(player *p);             // where playback is, in seconds
int player_buffering(player *p);            // 1 while it waits for data (the clock stands still)
void player_seek(player *p, double seconds);    // (nothing happens on a live video)
int player_live(player *p);

// The caller's side (one thread). Ask for sound at the rate it plays (48 frames a millisecond): each call returns
// either all `frames` (the clock moves on by that much; silence where the video has none) or 0 (loading, buffering,
// ended: the clock stands still). pcm: frames x 2 samples.
int player_audio(player *p, int16_t *pcm, int frames);
// The picture for where the clock is now. Returns 1 and fills out (BC7_BYTES) when it is a new one, else 0.
int player_frame(player *p, uint8_t *out);
