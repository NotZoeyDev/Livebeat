// What files.c and media.c share about FFmpeg's frames.
#pragma once
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include <stdbool.h>

// The frame in sRGB with straight alpha, NULL when it does not work. `*with` is made the first time and kept for the next.
AVFrame *to_bgra(SwsContext **with, AVFrame *from, int width, int height);
bool has_alpha(const AVFrame *f);
// How often to turn it to the right, from a file's display matrix or NULL.
int quarters_of(const int32_t *matrix);
