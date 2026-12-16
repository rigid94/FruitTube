// bc7.h - one video frame as the phone's texture wants it: 256 x 256, BC7 mode 6 blocks in the texture's tiled
// order (the same layout as sdk/layout/phonekit/picture.py's bc7()).
#pragma once
#include <stdint.h>

#define BC7_SIDE 256
#define BC7_BYTES (BC7_SIDE * BC7_SIDE)   // 16 bytes for each 4 x 4 block

// rgba: BC7_SIDE x BC7_SIDE pixels, 4 bytes each (alpha is ignored: the frame is opaque), rows `stride` bytes apart.
void bc7_pack(const uint8_t *rgba, int stride, uint8_t *out);
// Back to pixels (the PC test: what the game's decoder shows). rgb: BC7_SIDE x BC7_SIDE x 3.
void bc7_unpack(const uint8_t *in, uint8_t *rgb);
