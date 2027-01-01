// NDI: pictures to and from other computers on the network, the same on every system. Its library is not a part of
// Livebeat. It is looked for when someone first wants it, and without it everything else works.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// --- Out ---
// A finished frame: BGRA without transparency, from the top row. `done` is called once nobody reads it any more, on any
// thread, and that can be right away.
typedef struct { const void *pixels; size_t stride; uint32_t width, height, fps; void (*done)(void *context); void *context; } NdiFrame;
// Any thread: whether somebody watches, so a frame is worth copying.
bool ndi_wants(void);
// Any thread. A frame that still waits is dropped for this one: a slow network holds up nobody.
void ndi_give(NdiFrame frame);
// Main thread: sends no more, and returns when no frame is in use.
void ndi_stop(void);

// --- In ---
typedef struct NdiInput NdiInput;
typedef struct { const uint8_t *pixels; size_t stride; uint32_t width, height; float aspect; bool clear; } NdiPicture; // `aspect` is the height by the width
// Main thread. Receives what is sent under that name, whether it is there yet or not. `got` is called for every picture
// on a thread of its own. NULL without NDI.
NdiInput *ndi_open(const char *name, void (*got)(void *context, const NdiPicture *picture), void *context);
// Afterwards `got` is not called any more. It waits for a call to end, so hold nothing `got` takes.
void ndi_shut(NdiInput *input);
// Main thread: whether someone sends under that name now.
bool ndi_is_there(NdiInput *input);
// Writes a picture as premultiplied BGRA.
void ndi_copy(const NdiPicture *picture, void *to, size_t stride);
// Main thread: the names there are but this app's own, one a line, with a zero behind them.
void ndi_names(char *out, size_t cap);
// Why there is no NDI, or NULL when there is.
const char *ndi_missing(void);
