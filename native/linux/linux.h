// Shared inside native/linux/: the device, pictures, PipeWire and small helpers. The C ABI is ../viz.h.
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "../viz.h"
#include "../model.h"

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define COUNT(list) (sizeof(list) / sizeof *(list))

typedef struct {
    VkInstance instance;
    VkPhysicalDevice card;
    VkDevice device; // none while nothing is open
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t family;
    VkQueue queue;
    pthread_mutex_t queue_lock; // held to submit and to present
    VkSemaphore finished; // counts the frames the card is done with
    bool shares; // it can lend its memory to other programs
    bool is_preview; // also while nothing is open, as on the Mac
} Gpu;
extern Gpu gpu;

// A picture on the card. Whoever holds one keeps it from going, a frame on its way through the card as well.
// It can always be read by shaders, except while the render thread draws into it.
typedef struct {
    atomic_int held;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view, target; // the second one only for drawing
    VkFormat format;
    uint32_t width, height, mips;
    bool fresh; // nothing is in it yet
} Picture;

Picture *picture_hold(Picture *p);
void picture_drop(Picture *p);
void picture_swap(Picture **place, Picture *p); // puts `p` there and drops the one before
enum { FOR_SHADERS = 0, FOR_DRAWING = 1, WITH_MIPS = 2 };
// NULL when there is no memory. Without pixels it is empty until the render thread draws into it.
Picture *picture_make(VkFormat format, uint32_t width, uint32_t height, uint32_t how, const void *pixels, size_t stride);
// Puts other pixels into one that nobody else holds.
bool picture_fill(Picture *p, const void *pixels, size_t stride);

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped; // for the processor, if it was asked for
    size_t size;
} Buffer;
enum { ON_CARD, TO_CARD, FROM_CARD };
bool buffer_make(Buffer *b, size_t size, VkBufferUsageFlags use, int where);
void buffer_free(Buffer *b);
uint32_t memory_kind(uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags liked);
void image_barrier(VkCommandBuffer to, VkImage image, uint32_t mips, VkImageLayout before, VkImageLayout after);

// --- Text and files (files.c) ---
// The whole path, malloc'd, and `~` as the user's folder. NULL and a reason when it is broken.
char *whole_path(const uint8_t *path, size_t len);
char *text_of(const uint8_t *text, size_t len); // malloc'd, with a zero behind it
const char *file_name(const char *path);
size_t give_text(const char *text, uint8_t *out, size_t cap); // copies what fits, returns the whole length
// `largest` limits both sides and turns photos upright; 0 does neither.
Picture *read_image(const char *file, uint32_t largest);
bool write_picture(const uint8_t *bgra, uint32_t stride, uint32_t w, uint32_t h, const char *file, uint32_t width);
bool is_image_name(const char *name);
// sRGB to premultiplied linear light, from BGRA to halves in RGBA.
void to_linear(const uint8_t *from, uint16_t *to, size_t count);
uint8_t *draw_letters(uint32_t *width, uint32_t *height); // malloc'd, white on black

// --- Media (media.c) ---
Picture *media_picture(int index); // what a medium shows now, held for the caller, or NULL
void media_wait(void); // until no thread works on media any more

// --- PipeWire (pipe.c) ---
struct pw_stream;
struct pw_properties;
struct pw_stream_events;
// One end of ours. It is connected anew when PipeWire was away.
typedef struct End {
    struct pw_stream *stream; // none while PipeWire is away
    void (*connect)(struct End *end); // makes the stream, with the lock held
    void *hook[8]; // a struct spa_hook
    struct End *next;
} End;
bool pipe_open(void); // false and a reason when PipeWire does not run
void pipe_lock(void);
void pipe_unlock(void);
struct pw_core *pipe_core(void);
void pipe_add(End *end); // connects it
void pipe_remove(End *end); // no callback of it runs after this
enum { A_SOURCE, A_SINK, A_CAMERA, AN_APP }; // what listens, what plays, and what sends pictures
// The names of all of these kinds, one a line. Returns malloc'd text.
char *pipe_names(uint32_t kinds, const char *after_sink, const char *between);
typedef struct { char target[24]; int kind; } Found;
bool pipe_find(uint32_t kinds, const char *name, const char *after_sink, bool part, Found *found);
// Whether the input in use hears what the output `target` plays, or without a target, what any may.
bool heard_is(const char *target);
void pipe_hide(uint32_t node); // our own output, which is no input

// --- The output for other apps (share.c) ---
bool share_open(const char *name);
void share_close(void);
void share_format(uint32_t width, uint32_t height, uint32_t fps);
// Render thread: copies the finished picture into what the others read, if anyone does. `frame` is what `gpu.finished`
// counts to when it is done.
void share_frame(VkCommandBuffer to, Picture *from, uint64_t frame);
void share_submitted(void);
bool share_has_clients(void);

// --- Models (mesh.c) ---
typedef struct { atomic_int held; Buffer buffer; uint32_t corners; Model *model; Picture **textures; } Body; // `model` only for those that bring more than corners
Body *body_hold(uint32_t place); // NULL when there is none
void body_drop(Body *b);

// --- Renderer (engine.c) ---
double seconds_now(void);
// The last finished frame for the output's window, held for the caller; NULL while there is none.
Picture *screen_frame(uint64_t *serial);
void screen_stop_copies(void);
VkPipeline show_pipeline(VkFormat format); // the caller destroys it
void show_picture(VkCommandBuffer to, VkPipeline pipeline, const Picture *p); // a whole viewport of it
void name_thread(const char *name);
