// Vulkan renderer and frame clock: the twin of ../mac/engine.m and ../win/engine.c. It draws with ../win/scene.hlsl,
// which glslang turns into what Vulkan takes, so there is no third copy of the shaders.
#include "linux.h"
#include "../ndi.h"

#include <errno.h>
#include <math.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

Gpu gpu = {.queue_lock = PTHREAD_MUTEX_INITIALIZER, .is_preview = true};
bool viz_is_preview(void) { return gpu.is_preview; }

// --- Errors -------------------------------------------------------------------------------

static _Thread_local char last_error[4096];

void viz_fail(const char *fmt, ...) {
    char text[sizeof last_error]; // what it is told may come from the last error itself
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    memcpy(last_error, text, sizeof text);
}

uint64_t viz_last_error(uint8_t *out, size_t cap) { return give_text(last_error, out, cap); }

// --- State --------------------------------------------------------------------------------

enum { OF_OUTPUT, OF_CUE, OF_ROOM, FOR_SCREEN, COPIES }; // the last one in full size
enum { PREVIEWS = 6, FRAMES_IN_FLIGHT = 3, GPU_SAMPLES = 4096, SOUND_WIDTH = 512, BLOOM_LEVELS = 6, GLOW_LEVELS = 4, PICTURE_LIFE = 1800, MAX_BANDS = 512, BAND_SEGMENTS = 48, MOST_HELD = 256 };
static const VkFormat SCENE_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT, SCREEN_FORMAT = VK_FORMAT_B8G8R8A8_UNORM, PANE_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
static const VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;
static const VkSampleCountFlagBits SOLID_SAMPLES = VK_SAMPLE_COUNT_4_BIT;
// The bindings scene.hlsl gets from `viz_spirv`.
enum { SET_PLACE, MORE_PLACE, DRAW_PLACE, BONE_PLACE, PLACES, AT_MOVING = VIZ_AT_BUFFERS, AT_SHAPES = VIZ_AT_BUFFERS + 8, AT_OTHERS = VIZ_AT_BUFFERS + 11, AT_SIZES = VIZ_AT_TEXTURES, SIZES = 7, AT_LETTERS = VIZ_AT_TEXTURES + 9, AT_SHOWN };
enum { SLOT = 48 }; // smaller blocks of settings are filled up to this

static const float FRAME_BUDGET = 0.93f; // of the time a frame lasts

typedef enum { SHAPE_VERTEX, BAND_VERTEX, SCREEN_VERTEX, SPARK_VERTEX, SOLID_VERTEX, SKIN_VERTEX, VERTICES } Vertex;
static const char *const vertex_names[VERTICES] = {"shape_vertex", "band_vertex", "screen_vertex", "spark_vertex", "solid_vertex", "skin_vertex"};
// The effects by their pass, then those no pass names.
enum { SHAPE = VIZ_KINDS, SPARK, SOLID, CUTOUT, SHRINK, STRETCH, SHOW, FRAGMENTS };
static const char *const fragment_names[FRAGMENTS] = {
    [VIZ_TRAILS] = "trail_fragment", [VIZ_GLOW] = "glow_fragment", [VIZ_VIGNETTE] = "vignette_fragment", [VIZ_MASK] = "mask_fragment",
    [VIZ_FINISH] = "finish_fragment", [VIZ_BLEND] = "blend_fragment", [VIZ_COLOUR] = "colour_fragment",
    [VIZ_KALEIDOSCOPE] = "kaleidoscope_fragment", [VIZ_BLUR] = "blur_fragment", [VIZ_SPLIT] = "split_fragment",
    [VIZ_MIRROR] = "mirror_fragment", [VIZ_GLITCH] = "glitch_fragment", [VIZ_GRADIENT] = "gradient_fragment",
    [VIZ_TUNNEL] = "tunnel_fragment", [VIZ_PIXELATE] = "pixelate_fragment", [VIZ_HALFTONE] = "halftone_fragment",
    [VIZ_ASCII] = "ascii_fragment", [VIZ_EDGES] = "edges_fragment", [VIZ_POSTERIZE] = "posterize_fragment",
    [VIZ_RECOLOUR] = "recolour_fragment", [VIZ_WARP] = "warp_fragment", [VIZ_DISPLACE] = "displace_fragment",
    [VIZ_TILES] = "tiles_fragment", [VIZ_TV] = "tv_fragment", [VIZ_RAYS] = "rays_fragment", [VIZ_CUT] = "cut_fragment", [VIZ_FEEDBACK] = "feedback_fragment",
    [SHAPE] = "shape_fragment", [SPARK] = "spark_fragment", [SOLID] = "solid_fragment", [CUTOUT] = "cutout_fragment", [SHRINK] = "shrink_fragment",
    [STRETCH] = "stretch_fragment", [SHOW] = "show_fragment",
};
// Vulkan wants to know all about a pass beforehand. The fragments on the whole screen by their number, then these.
enum { DRAW_SHAPES = FRAGMENTS, DRAW_BANDS, DRAW_SPARKS, DRAW_SOLIDS, DRAW_LINES, DRAW_SHADOW, DRAW_CUTOUT, DRAW_PANE, PIPELINES };

typedef struct { atomic_int held; VkPipeline pipeline; char *source; } Shader;
typedef struct { Picture *picture; Buffer pixels; } Copy; // the second one for the app's own window

// One frame on its way through the card.
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer commands;
    VkQueryPool clock;
    uint64_t done; // what `gpu.finished` counts to
    bool busy, has_cue;
    int place[COPIES]; // of its copies, -1 without one
    int ndi; // its copy for NDI from 1, or 0
    Buffer shapes, constants, sound;
    size_t used; // of the constants
    Picture *pictures[MOST_HELD];
    Shader *shaders[VIZ_SHADERS];
    Body *bodies[MOST_HELD];
    uint32_t picture_count, body_count;
} Flight;

static struct {
    VkDescriptorSetLayout set, shader_set, skin_set;
    VkPipelineLayout layout, shader_layout, skin_layout;
    VkSampler samplers[4], repeat; // as numbered in scene.hlsl; the last one is for shaders
    VkShaderModule screen_vertex, skin_vertex, show_fragment;
    VkPipeline pipelines[PIPELINES], stir;
    PFN_vkCmdPushDescriptorSetKHR push;
    size_t slot; // how far apart constants have to be
    float tick; // of the card's clock, in nanoseconds
    uint32_t max_shapes, width, height;
    Picture *pictures[VIZ_PICTURES]; // made when a pass first needs them
    uint32_t picture_used[VIZ_PICTURES]; // the last frame that did
    Picture *bloom[BLOOM_LEVELS];
    Buffer clouds[VIZ_CLOUDS]; // particles, made when a node first has some
    struct { VkImage image; VkDeviceMemory memory; VkImageView view; } many, many_depth; // the bodies before their edges are smoothed
    Picture *skins[2]; // what shaders paint on the body that comes next: its colour and depth, and what it is made of
    Picture skin_depth;
    Picture shadow; // how far the light of a lamp gets, made when one first throws a shadow
    Picture *low; // shaders at less than full size draw here first
    Picture *sound[VIZ_EARS], *target, *black, *clear, *letters;
    Picture *cue; // the scene being prepared, made when there first is one
    Picture *room; // a 3D scene as someone looks around in it, the same
    Flight flights[FRAMES_IN_FLIGHT];
    uint32_t frame; // render thread only, as is everything above once it is open
    uint64_t gpu_end;
    pthread_mutex_t frame_lock; // held while a frame is written down; taken before `lock`

    pthread_mutex_t lock; // guards everything below
    Shader *shaders[VIZ_SHADERS];
    Picture *images[VIZ_IMAGES];
    char *image_paths[VIZ_IMAGES];
    Copy copies[COPIES][PREVIEWS];
    int shown[COPIES]; // finished last, -1 before the first
    int reading[COPIES]; // the app's window copies this one just now
    uint64_t serial[COPIES], taken[COPIES];
    float gpu_ms[GPU_SAMPLES];
    size_t gpu_count;
    float shape_count, screens, pass_count;
    uint32_t cue_slow; // frames in a row with a cue that took the card too long
} viz = {.frame_lock = PTHREAD_MUTEX_INITIALIZER, .lock = PTHREAD_MUTEX_INITIALIZER};

static atomic_bool stop_requested;
static atomic_ullong gpu_errors;

double seconds_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

void name_thread(const char *name) { prctl(PR_SET_NAME, name); }

// --- Memory -------------------------------------------------------------------------------

// The kind of memory that has all `wanted` and, if there is one, all `liked` too.
uint32_t memory_kind(uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags liked) {
    for (int strict = 1; strict >= 0; strict--) {
        const VkMemoryPropertyFlags need = strict ? wanted | liked : wanted;
        for (uint32_t i = 0; i < gpu.memory.memoryTypeCount; i++) {
            if (allowed >> i & 1 && (gpu.memory.memoryTypes[i].propertyFlags & need) == need) return i;
        }
    }
    return UINT32_MAX;
}

bool buffer_make(Buffer *b, size_t size, VkBufferUsageFlags use, int where) {
    *b = (Buffer){.size = size};
    if (!gpu.device) return false;
    const VkBufferCreateInfo wanted = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    if (vkCreateBuffer(gpu.device, &wanted, NULL, &b->buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(gpu.device, b->buffer, &needs);
    const VkMemoryPropertyFlags must = where == ON_CARD ? 0 : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // On many cards the processor only reaches a small part of the memory, so it may be full before the rest is.
    const VkMemoryPropertyFlags liked[2] = {where == FROM_CARD ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    for (int i = 0; i < 2 && !b->memory; i++) {
        const VkMemoryAllocateInfo room = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size, .memoryTypeIndex = memory_kind(needs.memoryTypeBits, must, liked[i])};
        if (room.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(gpu.device, &room, NULL, &b->memory) != VK_SUCCESS) b->memory = VK_NULL_HANDLE;
    }
    if (!b->memory || vkBindBufferMemory(gpu.device, b->buffer, b->memory, 0) != VK_SUCCESS
        || (where != ON_CARD && vkMapMemory(gpu.device, b->memory, 0, VK_WHOLE_SIZE, 0, &b->mapped) != VK_SUCCESS)) {
        buffer_free(b);
        return false;
    }
    return true;
}

void buffer_free(Buffer *b) {
    if (b->buffer) vkDestroyBuffer(gpu.device, b->buffer, NULL);
    if (b->memory) vkFreeMemory(gpu.device, b->memory, NULL);
    *b = (Buffer){0};
}

static VkImageView make_view(VkImage image, VkFormat format, uint32_t mips) {
    const VkImageViewCreateInfo wanted = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {format == DEPTH_FORMAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1},
    };
    VkImageView made = VK_NULL_HANDLE;
    vkCreateImageView(gpu.device, &wanted, NULL, &made);
    return made;
}

static bool make_image(VkFormat format, uint32_t width, uint32_t height, uint32_t mips, VkSampleCountFlagBits samples, VkImageUsageFlags use, VkImage *image, VkDeviceMemory *memory) {
    const VkImageCreateInfo wanted = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {width, height, 1},
        .mipLevels = mips, .arrayLayers = 1, .samples = samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use,
    };
    VkMemoryRequirements needs;
    if (vkCreateImage(gpu.device, &wanted, NULL, image) != VK_SUCCESS) return false;
    vkGetImageMemoryRequirements(gpu.device, *image, &needs);
    const VkMemoryAllocateInfo room = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size, .memoryTypeIndex = memory_kind(needs.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    return room.memoryTypeIndex != UINT32_MAX && vkAllocateMemory(gpu.device, &room, NULL, memory) == VK_SUCCESS && vkBindImageMemory(gpu.device, *image, *memory, 0) == VK_SUCCESS;
}

static void barrier_for(VkCommandBuffer to, VkImage image, VkImageAspectFlags what, uint32_t first, uint32_t mips, VkImageLayout before, VkImageLayout after) {
    // Each pass reads what the one before wrote, so there is nothing to win by telling more exactly who waits for whom.
    const VkImageMemoryBarrier2 one = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = before, .newLayout = after, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {what, first, mips, 0, 1},
    };
    vkCmdPipelineBarrier2(to, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &one});
}

void image_barrier(VkCommandBuffer to, VkImage image, uint32_t mips, VkImageLayout before, VkImageLayout after) { barrier_for(to, image, VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, before, after); }

static void memory_barrier(VkCommandBuffer to) {
    const VkMemoryBarrier2 all = {
        VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier2(to, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &all});
}

// --- Errands: copies outside of frames ------------------------------------------------------

typedef struct Errand {
    VkCommandPool pool;
    VkCommandBuffer commands;
    VkFence done;
    Buffer pixels; // kept, as videos bring one frame of the same size after another
    struct Errand *next;
} Errand;
static Errand *idle_errands;
static pthread_mutex_t errands_lock = PTHREAD_MUTEX_INITIALIZER;

static void errand_free(Errand *e) {
    if (!e) return;
    buffer_free(&e->pixels);
    if (e->done) vkDestroyFence(gpu.device, e->done, NULL);
    if (e->pool) vkDestroyCommandPool(gpu.device, e->pool, NULL);
    free(e);
}

static Errand *errand_begin(size_t bytes) {
    pthread_mutex_lock(&errands_lock);
    Errand *e = idle_errands;
    if (e) idle_errands = e->next;
    pthread_mutex_unlock(&errands_lock);
    if (!e) {
        if (!(e = calloc(1, sizeof *e))) return NULL;
        const VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = gpu.family};
        bool ok = vkCreateCommandPool(gpu.device, &pool, NULL, &e->pool) == VK_SUCCESS;
        const VkCommandBufferAllocateInfo one = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = e->pool, .commandBufferCount = 1};
        ok = ok && vkAllocateCommandBuffers(gpu.device, &one, &e->commands) == VK_SUCCESS
          && vkCreateFence(gpu.device, &(VkFenceCreateInfo){VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &e->done) == VK_SUCCESS;
        if (!ok) {
            errand_free(e);
            return NULL;
        }
    }
    if (e->pixels.size < bytes || e->pixels.size > MAX(bytes, 1 << 20) * 4) {
        buffer_free(&e->pixels);
        // Read back as well by `viz_snapshot`, hence cached if there is such memory.
        if (!buffer_make(&e->pixels, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, FROM_CARD)) {
            errand_free(e);
            return NULL;
        }
    }
    vkResetCommandPool(gpu.device, e->pool, 0);
    vkBeginCommandBuffer(e->commands, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT});
    return e;
}

static bool errand_send(Errand *e) {
    vkEndCommandBuffer(e->commands);
    vkResetFences(gpu.device, 1, &e->done);
    const VkCommandBufferSubmitInfo commands = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = e->commands};
    const VkSubmitInfo2 all = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &commands};
    pthread_mutex_lock(&gpu.queue_lock);
    const VkResult result = vkQueueSubmit2(gpu.queue, 1, &all, e->done);
    pthread_mutex_unlock(&gpu.queue_lock);
    return result == VK_SUCCESS;
}

static bool errand_wait(Errand *e) { return vkWaitForFences(gpu.device, 1, &e->done, VK_TRUE, 5000000000ull) == VK_SUCCESS; }

static void errand_end(Errand *e) {
    pthread_mutex_lock(&errands_lock);
    e->next = idle_errands;
    idle_errands = e;
    pthread_mutex_unlock(&errands_lock);
}

// --- Pictures -----------------------------------------------------------------------------

Picture *picture_hold(Picture *p) {
    if (p) atomic_fetch_add(&p->held, 1);
    return p;
}

void picture_drop(Picture *p) {
    if (!p || atomic_fetch_sub(&p->held, 1) > 1) return;
    if (p->target && p->target != p->view) vkDestroyImageView(gpu.device, p->target, NULL);
    if (p->view) vkDestroyImageView(gpu.device, p->view, NULL);
    if (p->image) vkDestroyImage(gpu.device, p->image, NULL);
    if (p->memory) vkFreeMemory(gpu.device, p->memory, NULL);
    free(p);
}

void picture_swap(Picture **place, Picture *p) {
    Picture *before = *place;
    *place = p;
    picture_drop(before);
}

static size_t pixel_size(VkFormat format) { return format == SCENE_FORMAT ? 8 : format == VK_FORMAT_R8_UNORM ? 1 : 4; }

bool picture_fill(Picture *p, const void *pixels, size_t stride) {
    const size_t row = p->width * pixel_size(p->format);
    Errand *e = errand_begin(row * p->height);
    if (!e) return false;
    if (stride == row) memcpy(e->pixels.mapped, pixels, row * p->height);
    else for (uint32_t y = 0; y < p->height; y++) memcpy((uint8_t *)e->pixels.mapped + y * row, (const uint8_t *)pixels + y * stride, row);
    image_barrier(e->commands, p->image, p->mips, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {p->width, p->height, 1}};
    vkCmdCopyBufferToImage(e->commands, e->pixels.buffer, p->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole);
    int32_t w = (int32_t)p->width, h = (int32_t)p->height;
    for (uint32_t i = 1; i < p->mips; i++) {
        const int32_t half_w = MAX(w / 2, 1), half_h = MAX(h / 2, 1);
        barrier_for(e->commands, p->image, VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkImageBlit smaller = {
            {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1}, {{0, 0, 0}, {w, h, 1}},
            {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1}, {{0, 0, 0}, {half_w, half_h, 1}},
        };
        vkCmdBlitImage(e->commands, p->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &smaller, VK_FILTER_LINEAR);
        barrier_for(e->commands, p->image, VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        w = half_w;
        h = half_h;
    }
    barrier_for(e->commands, p->image, VK_IMAGE_ASPECT_COLOR_BIT, p->mips - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const bool ok = errand_send(e) && errand_wait(e);
    errand_end(e);
    if (!ok) atomic_fetch_add(&gpu_errors, 1);
    p->fresh = false;
    return ok;
}

Picture *picture_make(VkFormat format, uint32_t width, uint32_t height, uint32_t how, const void *pixels, size_t stride) {
    Picture *p = gpu.device && width && height ? calloc(1, sizeof *p) : NULL;
    if (!p) return NULL;
    *p = (Picture){.format = format, .width = width, .height = height, .mips = 1, .fresh = true};
    atomic_init(&p->held, 1);
    if (how & WITH_MIPS) while (MAX(width, height) >> p->mips) p->mips++;
    const VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                | (how & (FOR_DRAWING | WITH_MIPS) ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0) | (how & FOR_DRAWING ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0);
    bool ok = make_image(format, width, height, p->mips, VK_SAMPLE_COUNT_1_BIT, use, &p->image, &p->memory) && (p->view = make_view(p->image, format, p->mips));
    if (ok && how & FOR_DRAWING) p->target = p->view;
    if (ok && pixels) ok = picture_fill(p, pixels, stride);
    if (ok) return p;
    picture_drop(p);
    return NULL;
}

// Render thread: a new picture has to be empty rather than whatever was in that memory.
static void settle(VkCommandBuffer to, Picture *p) {
    if (!p->fresh) return;
    p->fresh = false;
    image_barrier(to, p->image, p->mips, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdClearColorImage(to, p->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &(VkClearColorValue){0}, 1, &(VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, p->mips, 0, 1});
    image_barrier(to, p->image, p->mips, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// --- Shaders ------------------------------------------------------------------------------

static const char scene_hlsl[] = {
#embed "../win/scene.hlsl"
    , 0
};

typedef struct { const char *entry; char stage; VkShaderModule made; char why[512]; } Build;

static VkShaderModule module_of(const uint32_t *words, size_t count) {
    VkShaderModule made = VK_NULL_HANDLE;
    vkCreateShaderModule(gpu.device, &(VkShaderModuleCreateInfo){VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = count * sizeof *words, .pCode = words}, NULL, &made);
    return made;
}

static void compile_one(void *context) {
    Build *b = context;
    size_t count = 0;
    uint32_t *words = viz_spirv(scene_hlsl, b->entry, b->stage, &count);
    if (words) b->made = module_of(words, count);
    if (!b->made) snprintf(b->why, sizeof b->why, "%s", words ? "the driver does not take it" : last_error);
    free(words);
}

typedef struct {
    VkShaderModule vertex, fragment;
    const char *vertex_name, *fragment_name;
    VkPipelineLayout layout;
    VkFormat format;
    bool strip, over; // premultiplied, so one state both covers and adds light
    enum { NO_DEPTH, NEAREST, ALL } depth; // which of the bodies in a pixel show: any, the nearest, or all in front of that
    bool dark; // only how deep things are, for a shadow
    bool cut; // but only where its fragments say
    bool skin; // into both of `skins`
    VkPipeline made;
} Plan;

static void plan_one(void *context) {
    Plan *p = context;
    const VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = p->vertex, .pName = p->vertex_name},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = p->fragment, .pName = p->fragment_name},
    };
    const VkPipelineColorBlendAttachmentState blend = {
        .blendEnable = p->over, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 15,
    };
    const VkDynamicState moving[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineRenderingCreateInfo into = {
        VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = p->dark ? 0 : p->skin ? 2 : 1, .pColorAttachmentFormats = (VkFormat[2]){p->format, p->format}, .depthAttachmentFormat = p->depth ? DEPTH_FORMAT : VK_FORMAT_UNDEFINED,
    };
    const VkGraphicsPipelineCreateInfo all = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &into, .stageCount = p->dark && !p->cut ? 1 : 2, .pStages = stages, .layout = p->layout,
        .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO},
        .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = p->strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST},
        .pViewportState = &(VkPipelineViewportStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1},
        .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f},
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = p->depth && !p->dark && !p->skin ? SOLID_SAMPLES : VK_SAMPLE_COUNT_1_BIT},
        .pDepthStencilState = &(VkPipelineDepthStencilStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = p->depth != NO_DEPTH, .depthWriteEnable = p->depth == NEAREST, .depthCompareOp = p->depth == NO_DEPTH ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_LESS},
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = p->dark ? 0 : p->skin ? 2 : 1, .pAttachments = (VkPipelineColorBlendAttachmentState[2]){blend, blend}},
        .pDynamicState = &(VkPipelineDynamicStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = moving},
    };
    if (vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &all, NULL, &p->made) != VK_SUCCESS) p->made = VK_NULL_HANDLE;
}

// Does `work` for each of `count` things of `size` bytes, on every core at once.
typedef struct { void (*work)(void *); char *things; size_t size, count; atomic_size_t next; } Crowd;
static void *join_in(void *context) {
    Crowd *c = context;
    for (size_t i; (i = atomic_fetch_add(&c->next, 1)) < c->count;) c->work(c->things + i * c->size);
    return NULL;
}
static void for_each(void *things, size_t count, size_t size, void (*work)(void *)) {
    Crowd crowd = {.work = work, .things = things, .size = size, .count = count};
    pthread_t threads[16];
    int others = (int)MIN(sysconf(_SC_NPROCESSORS_ONLN), (long)COUNT(threads)) - 1, started = 0;
    while (started < others && pthread_create(&threads[started], NULL, join_in, &crowd) == 0) started++;
    join_in(&crowd);
    for (int i = 0; i < started; i++) pthread_join(threads[i], NULL);
}

// Compiles all of scene.hlsl.
static bool make_shaders(void) {
    enum { STIR = VERTICES + FRAGMENTS, BUILDS };
    Build builds[BUILDS] = {0};
    for (int i = 0; i < VERTICES; i++) builds[i] = (Build){vertex_names[i], 'v'};
    for (int i = 0; i < FRAGMENTS; i++) builds[VERTICES + i] = (Build){fragment_names[i], 'f'};
    builds[STIR] = (Build){"stir", 'c'};
    Build *wanted[BUILDS], packed[BUILDS];
    size_t count = 0;
    for (int i = 0; i < BUILDS; i++) if (builds[i].entry) wanted[count] = &builds[i], packed[count++] = builds[i];
    for_each(packed, count, sizeof *packed, compile_one);
    bool ok = true;
    for (size_t i = 0; i < count; i++) {
        *wanted[i] = packed[i];
        if (!ok || packed[i].made) continue;
        viz_fail("scene shaders: %s: %s", packed[i].entry, packed[i].why);
        ok = false;
    }
    Plan plans[PIPELINES] = {0};
    #define PLAN(place, vertex_at, fragment_at, ...) plans[place] = (Plan){.vertex = builds[vertex_at].made, .fragment = builds[VERTICES + (fragment_at)].made, .vertex_name = vertex_names[vertex_at], .fragment_name = fragment_names[fragment_at], .layout = viz.layout, __VA_ARGS__}
    for (int i = 0; i < FRAGMENTS; i++) {
        if (!fragment_names[i] || i == SHAPE || i == SPARK || i == SOLID || i == CUTOUT) continue;
        PLAN(i, SCREEN_VERTEX, i, .format = i == VIZ_FINISH || i == SHOW ? SCREEN_FORMAT : SCENE_FORMAT);
    }
    PLAN(DRAW_SHAPES, SHAPE_VERTEX, SHAPE, .format = SCENE_FORMAT, .strip = true, .over = true);
    PLAN(DRAW_BANDS, BAND_VERTEX, SHAPE, .format = SCENE_FORMAT, .strip = true, .over = true);
    PLAN(DRAW_SPARKS, SPARK_VERTEX, SPARK, .format = SCENE_FORMAT, .strip = true, .over = true);
    PLAN(DRAW_SOLIDS, SOLID_VERTEX, SOLID, .format = SCENE_FORMAT, .depth = NEAREST);
    PLAN(DRAW_LINES, SOLID_VERTEX, SOLID, .format = SCENE_FORMAT, .over = true, .depth = ALL);
    PLAN(DRAW_SHADOW, SOLID_VERTEX, SOLID, .format = SCENE_FORMAT, .depth = NEAREST, .dark = true);
    PLAN(DRAW_CUTOUT, SOLID_VERTEX, CUTOUT, .format = SCENE_FORMAT, .depth = NEAREST, .dark = true, .cut = true);
    PLAN(DRAW_PANE, SCREEN_VERTEX, SHRINK, .format = PANE_FORMAT);
    #undef PLAN
    if (ok) {
        Plan some[PIPELINES];
        int at[PIPELINES], planned = 0;
        for (int i = 0; i < PIPELINES; i++) if (plans[i].fragment) at[planned] = i, some[planned++] = plans[i];
        for_each(some, (size_t)planned, sizeof *some, plan_one);
        for (int i = 0; i < planned; i++) {
            viz.pipelines[at[i]] = some[i].made;
            if (ok && !some[i].made) viz_fail("scene shaders: the driver does not take %s", some[i].fragment_name);
            ok = ok && some[i].made;
        }
        const VkComputePipelineCreateInfo stir = {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = viz.layout,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = builds[STIR].made, .pName = "stir"},
        };
        if (ok && vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &stir, NULL, &viz.stir) != VK_SUCCESS) {
            viz_fail("scene shaders: the driver does not take stir");
            ok = false;
        }
    }
    // These are needed again, for shaders and for the output's window.
    viz.screen_vertex = builds[SCREEN_VERTEX].made;
    viz.skin_vertex = builds[SKIN_VERTEX].made;
    viz.show_fragment = builds[VERTICES + SHOW].made;
    for (int i = 0; i < BUILDS; i++) if (builds[i].made && i != SCREEN_VERTEX && i != SKIN_VERTEX && i != VERTICES + SHOW) vkDestroyShaderModule(gpu.device, builds[i].made, NULL);
    return ok;
}

VkPipeline show_pipeline(VkFormat format) {
    Plan p = {.vertex = viz.screen_vertex, .fragment = viz.show_fragment, .vertex_name = vertex_names[SCREEN_VERTEX], .fragment_name = fragment_names[SHOW], .layout = viz.layout, .format = format};
    plan_one(&p);
    return p.made;
}

static void shader_drop(Shader *s) {
    if (!s || atomic_fetch_sub(&s->held, 1) > 1) return;
    if (s->pipeline) vkDestroyPipeline(gpu.device, s->pipeline, NULL);
    free(s->source);
    free(s);
}

uint64_t viz_shader_load(const uint8_t *glsl, size_t glsl_len, uint32_t on_body) {
    // Only the window thread loads shaders.
    uint64_t place = UINT64_MAX;
    for (int i = VIZ_SHADERS - 1; i >= 0; i--) {
        const Shader *known = viz.shaders[i];
        if (known && strlen(known->source) == glsl_len && memcmp(known->source, glsl, glsl_len) == 0) return (uint64_t)i;
        if (!known) place = (uint64_t)i;
    }
    if (place == UINT64_MAX) {
        viz_fail("%d shaders are loaded already; remove one first", VIZ_SHADERS);
        return UINT64_MAX;
    }
    if (!gpu.device) {
        viz_fail("no Vulkan device");
        return UINT64_MAX;
    }
    Shader *s = calloc(1, sizeof *s);
    if (!s || !(s->source = text_of(glsl, glsl_len))) {
        free(s);
        viz_fail("out of memory");
        return UINT64_MAX;
    }
    atomic_init(&s->held, 1);
    size_t count = 0;
    uint32_t *words = viz_spirv(s->source, NULL, 'f', &count);
    if (words) {
        Plan p = {.vertex = viz.screen_vertex, .fragment = module_of(words, count), .vertex_name = vertex_names[SCREEN_VERTEX], .fragment_name = "main", .layout = viz.shader_layout, .format = SCENE_FORMAT};
        if (on_body) {
            p.vertex = viz.skin_vertex;
            p.vertex_name = vertex_names[SKIN_VERTEX];
            p.layout = viz.skin_layout;
            p.depth = NEAREST;
            p.skin = true;
        }
        if (p.fragment) plan_one(&p);
        if (p.fragment) vkDestroyShaderModule(gpu.device, p.fragment, NULL);
        s->pipeline = p.made;
        if (!p.made) viz_fail("Vulkan: the graphics driver does not take this shader");
        free(words);
    }
    if (!s->pipeline) {
        shader_drop(s);
        return UINT64_MAX;
    }
    pthread_mutex_lock(&viz.lock);
    viz.shaders[place] = s;
    pthread_mutex_unlock(&viz.lock);
    return place;
}

void viz_shader_keep(uint64_t places) {
    pthread_mutex_lock(&viz.lock);
    for (int i = 0; i < VIZ_SHADERS; i++) {
        if (places >> i & 1) continue;
        shader_drop(viz.shaders[i]);
        viz.shaders[i] = NULL;
    }
    pthread_mutex_unlock(&viz.lock);
}

// --- Lifecycle ----------------------------------------------------------------------------

static bool has_extension(const VkExtensionProperties *all, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++) if (strcmp(all[i].extensionName, name) == 0) return true;
    return false;
}

static VkExtensionProperties *card_extensions(VkPhysicalDevice card, uint32_t *count) {
    *count = 0;
    vkEnumerateDeviceExtensionProperties(card, NULL, count, NULL);
    VkExtensionProperties *all = calloc(*count + 1, sizeof *all);
    if (!all) *count = 0;
    else vkEnumerateDeviceExtensionProperties(card, NULL, count, all);
    return all;
}

// How well a card suits, 0 when it cannot do what is needed here.
static int worth(VkPhysicalDevice card, uint32_t *family) {
    VkPhysicalDeviceProperties about;
    vkGetPhysicalDeviceProperties(card, &about);
    if (about.apiVersion < VK_API_VERSION_1_3) return 0;
    VkPhysicalDeviceVulkan13Features newer = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features new = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &newer};
    VkPhysicalDeviceFeatures2 can = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &new};
    vkGetPhysicalDeviceFeatures2(card, &can);
    uint32_t count;
    VkExtensionProperties *all = card_extensions(card, &count);
    const bool pushes = has_extension(all, count, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    free(all);
    if (!newer.dynamicRendering || !newer.synchronization2 || !new.timelineSemaphore || !pushes) return 0;
    VkQueueFamilyProperties families[16];
    uint32_t some = COUNT(families);
    vkGetPhysicalDeviceQueueFamilyProperties(card, &some, families);
    *family = UINT32_MAX;
    for (uint32_t i = some; i-- > 0;) if ((families[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) *family = i;
    if (*family == UINT32_MAX) return 0;
    switch (about.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 1;
        default: return 2;
    }
}

// The fastest card there is, and the processor when there is none.
static bool make_device(void) {
    static const char *const windows[] = {"VK_KHR_surface", "VK_KHR_wayland_surface", "VK_KHR_xcb_surface", "VK_KHR_xlib_surface"};
    const char *used[16];
    uint32_t count = 0, use = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
    VkExtensionProperties *all = calloc(count + 1, sizeof *all);
    if (all) vkEnumerateInstanceExtensionProperties(NULL, &count, all);
    for (size_t i = 0; all && i < COUNT(windows); i++) if (has_extension(all, count, windows[i])) used[use++] = windows[i];
    free(all);
    const VkApplicationInfo us = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Livebeat", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo wanted = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &us, .enabledExtensionCount = use, .ppEnabledExtensionNames = used};
    if (vkCreateInstance(&wanted, NULL, &gpu.instance) != VK_SUCCESS) {
        viz_fail("Vulkan does not start; install the Vulkan driver of your graphics card");
        return false;
    }
    VkPhysicalDevice cards[16];
    uint32_t card_count = COUNT(cards);
    vkEnumeratePhysicalDevices(gpu.instance, &card_count, cards);
    int best = 0;
    for (uint32_t i = 0; i < card_count; i++) {
        uint32_t family;
        const int is = worth(cards[i], &family);
        if (is <= best) continue;
        best = is;
        gpu.card = cards[i];
        gpu.family = family;
    }
    if (!best) {
        viz_fail("no graphics card here has a driver for Vulkan 1.3");
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(gpu.card, &gpu.memory);
    VkPhysicalDeviceProperties about;
    vkGetPhysicalDeviceProperties(gpu.card, &about);
    viz.tick = about.limits.timestampPeriod;
    viz.slot = MAX((size_t)about.limits.minUniformBufferOffsetAlignment, 64);

    use = 0;
    all = card_extensions(gpu.card, &count);
    used[use++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (has_extension(all, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) used[use++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    static const char *const lending[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME};
    gpu.shares = true;
    for (size_t i = 0; i < COUNT(lending); i++) gpu.shares = gpu.shares && has_extension(all, count, lending[i]);
    for (size_t i = 0; gpu.shares && i < COUNT(lending); i++) used[use++] = lending[i];
    free(all);
    VkPhysicalDeviceVulkan13Features newer = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = VK_TRUE, .synchronization2 = VK_TRUE};
    VkPhysicalDeviceVulkan12Features new = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &newer, .timelineSemaphore = VK_TRUE};
    const VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = gpu.family, .queueCount = 1, .pQueuePriorities = &(float){1.0f}};
    const VkDeviceCreateInfo device = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &new, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue, .enabledExtensionCount = use, .ppEnabledExtensionNames = used};
    if (vkCreateDevice(gpu.card, &device, NULL, &gpu.device) != VK_SUCCESS) {
        viz_fail("the graphics card %s does not start", about.deviceName);
        return false;
    }
    vkGetDeviceQueue(gpu.device, gpu.family, 0, &gpu.queue);
    viz.push = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(gpu.device, "vkCmdPushDescriptorSetKHR");
    return viz.push != NULL;
}

static bool make_states(void) {
    bool ok = true;
    const VkSamplerAddressMode outside[5] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT};
    for (int i = 0; i < 5; i++) {
        const VkSamplerCreateInfo wanted = {
            VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
            .mipmapMode = i == 0 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = outside[i], .addressModeV = outside[i], .addressModeW = outside[i], .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
            .maxLod = i == 4 ? 0.0f : VK_LOD_CLAMP_NONE, // shaders read pictures without mips, as on the Mac
        };
        ok = ok && vkCreateSampler(gpu.device, &wanted, NULL, i == 4 ? &viz.repeat : &viz.samplers[i]) == VK_SUCCESS;
    }
    VkDescriptorSetLayoutBinding places[PLACES + 4 + 6];
    uint32_t count = 0;
    #define PLACE(at, kind, many, fixed) places[count++] = (VkDescriptorSetLayoutBinding){(uint32_t)(at), kind, many, VK_SHADER_STAGE_ALL, fixed}
    for (int i = 0; i < PLACES; i++) PLACE(i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL);
    for (int i = 0; i < 4; i++) PLACE(VIZ_AT_SAMPLERS + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, &viz.samplers[i]);
    PLACE(AT_SHAPES, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL);
    PLACE(AT_OTHERS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL);
    PLACE(AT_SIZES, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SIZES, NULL);
    PLACE(AT_LETTERS, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, NULL);
    PLACE(AT_SHOWN, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, NULL);
    PLACE(AT_MOVING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL);
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = count, .pBindings = places};
    ok = ok && vkCreateDescriptorSetLayout(gpu.device, &set, NULL, &viz.set) == VK_SUCCESS;
    // Those of shadertoy.blood.
    count = 0;
    for (int i = 0; i < VIZ_CHANNELS; i++) PLACE(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, &viz.repeat);
    PLACE(VIZ_UNIFORM_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL);
    set.bindingCount = count;
    ok = ok && vkCreateDescriptorSetLayout(gpu.device, &set, NULL, &viz.shader_set) == VK_SUCCESS;
    // Those of surfaces.blood, with what the vertices of a body need.
    count = 0;
    for (int i = 0; i < PLACES; i++) PLACE(i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL);
    PLACE(AT_SHAPES, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL);
    PLACE(AT_OTHERS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL);
    PLACE(SKIN_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL);
    PLACE(SKIN_BINDING + 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, &viz.repeat);
    #undef PLACE
    set.bindingCount = count;
    ok = ok && vkCreateDescriptorSetLayout(gpu.device, &set, NULL, &viz.skin_set) == VK_SUCCESS;
    ok = ok && vkCreatePipelineLayout(gpu.device, &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &viz.skin_set}, NULL, &viz.skin_layout) == VK_SUCCESS;
    ok = ok && vkCreatePipelineLayout(gpu.device, &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &viz.set}, NULL, &viz.layout) == VK_SUCCESS;
    ok = ok && vkCreatePipelineLayout(gpu.device, &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &viz.shader_set}, NULL, &viz.shader_layout) == VK_SUCCESS;
    const VkSemaphoreTypeCreateInfo counting = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    ok = ok && vkCreateSemaphore(gpu.device, &(VkSemaphoreCreateInfo){VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &counting}, NULL, &gpu.finished) == VK_SUCCESS;
    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        Flight *f = &viz.flights[i];
        *f = (Flight){.place = {-1, -1, -1, -1}};
        ok = ok && vkCreateCommandPool(gpu.device, &(VkCommandPoolCreateInfo){VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = gpu.family}, NULL, &f->pool) == VK_SUCCESS;
        ok = ok && vkAllocateCommandBuffers(gpu.device, &(VkCommandBufferAllocateInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = f->pool, .commandBufferCount = 1}, &f->commands) == VK_SUCCESS;
        ok = ok && vkCreateQueryPool(gpu.device, &(VkQueryPoolCreateInfo){VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2}, NULL, &f->clock) == VK_SUCCESS;
        ok = ok && buffer_make(&f->shapes, MAX(viz.max_shapes, 1u) * sizeof(VizShape), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, TO_CARD);
        // One for each run of shapes at worst, and some for the passes.
        ok = ok && buffer_make(&f->constants, (viz.max_shapes + 8192) * viz.slot + 256 * ALL_BONES * BONE_FLOATS * sizeof(float), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, TO_CARD);
        ok = ok && buffer_make(&f->sound, SOUND_WIDTH * 2 * VIZ_EARS, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, TO_CARD);
    }
    return ok;
}

static bool make_letters(void) {
    uint32_t width = 0, height = 0;
    uint8_t *pixels = draw_letters(&width, &height);
    viz.letters = pixels ? picture_make(VK_FORMAT_R8_UNORM, width, height, WITH_MIPS, pixels, width) : NULL;
    free(pixels);
    return viz.letters;
}

static bool make_resources(const char *name, uint32_t width, uint32_t height) {
    if (!make_device()) return false;
    if (!make_states()) {
        viz_fail("Vulkan could not be set up");
        return false;
    }
    if (!make_shaders()) return false;
    bool ok = true;
    // These go by the canvas and not by the output's size, so light spreads as far in any.
    for (int i = 0; i < BLOOM_LEVELS; i++) ok = ok && (viz.bloom[i] = picture_make(SCENE_FORMAT, CANVAS_WIDTH >> (i + 1), CANVAS_HEIGHT >> (i + 1), FOR_DRAWING, NULL, 0));
    for (int e = 0; e < VIZ_EARS; e++) ok = ok && (viz.sound[e] = picture_make(VK_FORMAT_R8_UNORM, SOUND_WIDTH, 2, FOR_SHADERS, NULL, 0));
    ok = ok && (viz.target = picture_make(SCREEN_FORMAT, width, height, FOR_DRAWING, NULL, 0));
    ok = ok && (viz.black = picture_make(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, FOR_SHADERS, (const uint8_t[4]){0, 0, 0, 255}, 4));
    ok = ok && (viz.clear = picture_make(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, FOR_SHADERS, (const uint8_t[4]){0}, 4));
    if (!ok) {
        viz_fail("not enough GPU memory for %ux%u", width, height);
        return false;
    }
    if (!make_letters()) {
        viz_fail("could not draw the letters");
        return false;
    }
    share_format(width, height, 60);
    return !name[0] || share_open(name);
}

static void on_signal(int what) { viz_request_stop(); }

uint64_t viz_open(const uint8_t *name, size_t name_len, uint32_t width, uint32_t height, uint32_t max_shapes) {
    if (gpu.device) {
        viz_fail("the output is already open");
        return 0;
    }
    char title[256];
    if (name_len >= sizeof title) {
        viz_fail("the PipeWire name is too long");
        return 0;
    }
    memcpy(title, name, name_len);
    title[name_len] = 0;
    gpu.is_preview = name_len == 0;
    viz.max_shapes = max_shapes;
    viz.width = width;
    viz.height = height;
    for (int i = 0; i < COPIES; i++) viz.shown[i] = viz.reading[i] = -1;
    if (!make_resources(title, width, height)) {
        viz_close();
        return 0;
    }
    const struct sigaction stop = {.sa_handler = on_signal, .sa_flags = SA_RESTART};
    if (!gpu.is_preview) for (int i = 0; i < 3; i++) sigaction((int[]){SIGINT, SIGTERM, SIGHUP}[i], &stop, NULL);
    return 1;
}

// --- NDI output ---------------------------------------------------------------------------

// Copies of the output for the processor: one is sent over NDI, one waits, and the others are on their way through the card.
enum { NDI_COPIES = 5 };
static struct { Buffer pixels; uint32_t width, height; atomic_bool used; } ndi_copies[NDI_COPIES];

static void ndi_done(void *context) { atomic_store(&ndi_copies[(uintptr_t)context].used, false); }

static void copy_for_ndi(VkCommandBuffer to, Flight *flight) {
    flight->ndi = 0;
    if (!ndi_wants()) return;
    int at = 0;
    while (at < NDI_COPIES && atomic_load(&ndi_copies[at].used)) at++;
    if (at == NDI_COPIES) return; // sending takes longer than drawing, so this frame is left out
    const size_t size = (size_t)viz.width * viz.height * 4;
    if (ndi_copies[at].pixels.size != size) {
        buffer_free(&ndi_copies[at].pixels);
        if (!buffer_make(&ndi_copies[at].pixels, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, FROM_CARD)) return;
    }
    ndi_copies[at].width = viz.width;
    ndi_copies[at].height = viz.height;
    atomic_store(&ndi_copies[at].used, true);
    flight->ndi = at + 1;
    image_barrier(to, viz.target->image, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {viz.width, viz.height, 1}};
    vkCmdCopyImageToBuffer(to, viz.target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ndi_copies[at].pixels.buffer, 1, &whole);
    image_barrier(to, viz.target->image, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void give_to_ndi(Flight *flight, uint32_t fps) {
    if (!flight->ndi) return;
    const int at = flight->ndi - 1;
    flight->ndi = 0;
    ndi_give((NdiFrame){.pixels = ndi_copies[at].pixels.mapped, .stride = (size_t)ndi_copies[at].width * 4, .width = ndi_copies[at].width, .height = ndi_copies[at].height, .fps = fps, .done = ndi_done, .context = (void *)(uintptr_t)at});
}

static bool collect(void);

// Waits until the card is done with all frames.
static void wait_for_frames(void) {
    vkDeviceWaitIdle(gpu.device);
    collect();
}

static void free_shadow(void) {
    if (viz.shadow.view) vkDestroyImageView(gpu.device, viz.shadow.view, NULL);
    if (viz.shadow.image) vkDestroyImage(gpu.device, viz.shadow.image, NULL);
    if (viz.shadow.memory) vkFreeMemory(gpu.device, viz.shadow.memory, NULL);
    viz.shadow.view = VK_NULL_HANDLE;
    viz.shadow.image = VK_NULL_HANDLE;
    viz.shadow.memory = VK_NULL_HANDLE;
}

static void free_skins(void) {
    for (int i = 0; i < 2; i++) picture_swap(&viz.skins[i], NULL);
    if (viz.skin_depth.view) vkDestroyImageView(gpu.device, viz.skin_depth.view, NULL);
    if (viz.skin_depth.image) vkDestroyImage(gpu.device, viz.skin_depth.image, NULL);
    if (viz.skin_depth.memory) vkFreeMemory(gpu.device, viz.skin_depth.memory, NULL);
    viz.skin_depth.view = VK_NULL_HANDLE;
    viz.skin_depth.image = VK_NULL_HANDLE;
    viz.skin_depth.memory = VK_NULL_HANDLE;
}

static void free_many(void) {
    if (viz.many.view) vkDestroyImageView(gpu.device, viz.many.view, NULL);
    if (viz.many.image) vkDestroyImage(gpu.device, viz.many.image, NULL);
    if (viz.many.memory) vkFreeMemory(gpu.device, viz.many.memory, NULL);
    if (viz.many_depth.view) vkDestroyImageView(gpu.device, viz.many_depth.view, NULL);
    if (viz.many_depth.image) vkDestroyImage(gpu.device, viz.many_depth.image, NULL);
    if (viz.many_depth.memory) vkFreeMemory(gpu.device, viz.many_depth.memory, NULL);
    memset(&viz.many, 0, sizeof viz.many);
    memset(&viz.many_depth, 0, sizeof viz.many_depth);
}

uint64_t viz_resize(uint32_t width, uint32_t height) {
    pthread_mutex_lock(&viz.frame_lock);
    Picture *target = picture_make(SCREEN_FORMAT, width, height, FOR_DRAWING, NULL, 0);
    if (target) {
        pthread_mutex_lock(&gpu.queue_lock); // waiting for the card counts as using its queue
        wait_for_frames();
        pthread_mutex_unlock(&gpu.queue_lock);
        picture_swap(&viz.target, target);
        viz.width = width;
        viz.height = height;
        // The rest is made again when a frame needs it.
        for (int i = 0; i < VIZ_PICTURES; i++) picture_swap(&viz.pictures[i], NULL);
        free_many();
        free_skins();
        picture_swap(&viz.low, NULL);
        picture_swap(&viz.cue, NULL);
        picture_swap(&viz.room, NULL);
        share_format(width, height, 0);
    }
    pthread_mutex_unlock(&viz.frame_lock);
    return target != NULL;
}

static void copy_free(Copy *c) {
    picture_swap(&c->picture, NULL);
    buffer_free(&c->pixels);
}

void viz_close(void) {
    viz_screen_show(0);
    share_close();
    viz_media_keep(0);
    media_wait();
    if (gpu.device) wait_for_frames();
    ndi_stop();
    if (gpu.device) for (int i = 0; i < NDI_COPIES; i++) buffer_free(&ndi_copies[i].pixels);
    viz_image_keep(0);
    viz_shader_keep(0);
    viz_model_keep(0);
    if (gpu.device) {
        for (int which = 0; which < COPIES; which++) for (int i = 0; i < PREVIEWS; i++) copy_free(&viz.copies[which][i]);
        for (int i = 0; i < PIPELINES; i++) if (viz.pipelines[i]) vkDestroyPipeline(gpu.device, viz.pipelines[i], NULL);
        if (viz.stir) vkDestroyPipeline(gpu.device, viz.stir, NULL);
        if (viz.screen_vertex) vkDestroyShaderModule(gpu.device, viz.screen_vertex, NULL);
        if (viz.skin_vertex) vkDestroyShaderModule(gpu.device, viz.skin_vertex, NULL);
        if (viz.show_fragment) vkDestroyShaderModule(gpu.device, viz.show_fragment, NULL);
        for (int i = 0; i < VIZ_PICTURES; i++) picture_swap(&viz.pictures[i], NULL);
        for (int i = 0; i < BLOOM_LEVELS; i++) picture_swap(&viz.bloom[i], NULL);
        for (int i = 0; i < VIZ_CLOUDS; i++) buffer_free(&viz.clouds[i]);
        free_many();
        free_skins();
        free_shadow();
        Picture **rest[] = {&viz.low, &viz.target, &viz.black, &viz.clear, &viz.letters, &viz.cue, &viz.room};
        for (size_t i = 0; i < COUNT(rest); i++) picture_swap(rest[i], NULL);
        for (int e = 0; e < VIZ_EARS; e++) picture_swap(&viz.sound[e], NULL);
        for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
            Flight *f = &viz.flights[i];
            buffer_free(&f->shapes);
            buffer_free(&f->constants);
            buffer_free(&f->sound);
            if (f->clock) vkDestroyQueryPool(gpu.device, f->clock, NULL);
            if (f->pool) vkDestroyCommandPool(gpu.device, f->pool, NULL);
            *f = (Flight){0};
        }
        while (idle_errands) {
            Errand *e = idle_errands;
            idle_errands = e->next;
            errand_free(e);
        }
        if (viz.layout) vkDestroyPipelineLayout(gpu.device, viz.layout, NULL);
        if (viz.shader_layout) vkDestroyPipelineLayout(gpu.device, viz.shader_layout, NULL);
        if (viz.skin_layout) vkDestroyPipelineLayout(gpu.device, viz.skin_layout, NULL);
        if (viz.set) vkDestroyDescriptorSetLayout(gpu.device, viz.set, NULL);
        if (viz.shader_set) vkDestroyDescriptorSetLayout(gpu.device, viz.shader_set, NULL);
        if (viz.skin_set) vkDestroyDescriptorSetLayout(gpu.device, viz.skin_set, NULL);
        for (int i = 0; i < 4; i++) if (viz.samplers[i]) vkDestroySampler(gpu.device, viz.samplers[i], NULL);
        if (viz.repeat) vkDestroySampler(gpu.device, viz.repeat, NULL);
        if (gpu.finished) vkDestroySemaphore(gpu.device, gpu.finished, NULL);
        vkDestroyDevice(gpu.device, NULL);
    }
    if (gpu.instance) vkDestroyInstance(gpu.instance, NULL);
    gpu = (Gpu){.queue_lock = PTHREAD_MUTEX_INITIALIZER, .is_preview = true};
}

// --- Images -------------------------------------------------------------------------------

float viz_image_aspect(uint64_t slot) {
    pthread_mutex_lock(&viz.lock);
    const Picture *p = slot < VIZ_IMAGES ? viz.images[slot] : NULL;
    const float aspect = p ? (float)p->height / (float)p->width : 1.0f;
    pthread_mutex_unlock(&viz.lock);
    return aspect;
}

uint64_t viz_image_load(const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no file chosen");
        return UINT64_MAX;
    }
    char *file = whole_path(path, path_len);
    if (!file) return UINT64_MAX;
    // Only the window thread loads images, so a free slot stays free until it is filled below.
    uint64_t slot = UINT64_MAX;
    for (int i = VIZ_IMAGES - 1; i >= 0; i--) {
        if (viz.image_paths[i] && strcmp(viz.image_paths[i], file) == 0) {
            free(file);
            return (uint64_t)i;
        }
        if (!viz.image_paths[i]) slot = (uint64_t)i;
    }
    if (slot == UINT64_MAX) viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
    Picture *made = slot == UINT64_MAX ? NULL : read_image(file, 0);
    if (!made) {
        free(file);
        return UINT64_MAX;
    }
    pthread_mutex_lock(&viz.lock);
    viz.images[slot] = made;
    viz.image_paths[slot] = file;
    pthread_mutex_unlock(&viz.lock);
    return slot;
}

uint64_t viz_image_put(const char *key, const uint8_t *rgba, uint32_t width, uint32_t height) {
    uint64_t slot = UINT64_MAX;
    for (int i = VIZ_IMAGES - 1; i >= 0; i--) {
        if (viz.image_paths[i] && strcmp(viz.image_paths[i], key) == 0) return (uint64_t)i;
        if (!viz.image_paths[i]) slot = (uint64_t)i;
    }
    if (!rgba) return UINT64_MAX;
    if (slot == UINT64_MAX) {
        viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
        return UINT64_MAX;
    }
    char *name = strdup(key);
    Picture *made = name ? picture_make(VK_FORMAT_R8G8B8A8_UNORM, width, height, WITH_MIPS, rgba, (size_t)width * 4) : NULL;
    if (!made) {
        viz_fail("there is no memory for the letters");
        free(name);
        return UINT64_MAX;
    }
    pthread_mutex_lock(&viz.lock);
    viz.images[slot] = made;
    viz.image_paths[slot] = name;
    pthread_mutex_unlock(&viz.lock);
    return slot;
}

void viz_image_keep(uint64_t slots) {
    pthread_mutex_lock(&viz.lock);
    for (int i = 0; i < VIZ_IMAGES; i++) {
        if (slots >> i & 1) continue;
        // A frame being drawn holds on to the picture itself.
        picture_swap(&viz.images[i], NULL);
        free(viz.image_paths[i]);
        viz.image_paths[i] = NULL;
    }
    pthread_mutex_unlock(&viz.lock);
}

// --- Clock --------------------------------------------------------------------------------

static struct { uint64_t start, tick; uint32_t fps; } frame_clock = {.fps = 60}; // for pictures drawn without it
enum { SECOND = 1000000000 };

static uint64_t nanoseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * SECOND + (uint64_t)now.tv_nsec;
}

void viz_clock_start(uint32_t fps) {
    frame_clock.fps = fps;
    frame_clock.tick = 0;
    // Audio-style scheduling: this thread needs a little time soon after each deadline. Not every system allows it.
    static _Thread_local bool asked;
    if (!asked) {
        name_thread("livebeat render");
        pthread_setschedparam(pthread_self(), SCHED_RR | SCHED_RESET_ON_FORK, &(struct sched_param){.sched_priority = 5});
        prctl(PR_SET_TIMERSLACK, 1);
        asked = true;
    }
    share_format(0, 0, fps);
    frame_clock.start = nanoseconds();
}

uint64_t viz_clock_wait(void) {
    if (atomic_load(&stop_requested)) return VIZ_CLOCK_STOPPED;
    // Each deadline comes from the start time, so rounding never accumulates into drift.
    const uint64_t passed = nanoseconds() - frame_clock.start;
    const uint64_t due = passed / SECOND * frame_clock.fps + passed % SECOND * frame_clock.fps / SECOND;
    const uint64_t next = due > frame_clock.tick ? due : frame_clock.tick + 1;
    frame_clock.tick = next;
    const uint64_t at = frame_clock.start + next / frame_clock.fps * SECOND + next % frame_clock.fps * SECOND / frame_clock.fps;
    const struct timespec until = {.tv_sec = (time_t)(at / SECOND), .tv_nsec = (long)(at % SECOND)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR && !atomic_load(&stop_requested)) {}
    return atomic_load(&stop_requested) ? VIZ_CLOCK_STOPPED : next;
}

// --- Frame --------------------------------------------------------------------------------

// Looks which frames the card has finished. True when none is left.
static bool collect(void) {
    uint64_t reached = 0;
    if (vkGetSemaphoreCounterValue(gpu.device, gpu.finished, &reached) != VK_SUCCESS) return true;
    bool all_done = true;
    // Oldest first, as each one's time starts where the last ended.
    for (uint32_t n = 0; n < FRAMES_IN_FLIGHT; n++) {
        Flight *f = &viz.flights[(viz.frame + n) % FRAMES_IN_FLIGHT];
        if (!f->busy) continue;
        if (reached < f->done) {
            all_done = false;
            break;
        }
        f->busy = false;
        give_to_ndi(f, frame_clock.fps);
        for (uint32_t i = 0; i < f->picture_count; i++) picture_drop(f->pictures[i]);
        for (uint32_t i = 0; i < f->body_count; i++) body_drop(f->bodies[i]);
        for (int i = 0; i < VIZ_SHADERS; i++) {
            shader_drop(f->shaders[i]);
            f->shaders[i] = NULL;
        }
        f->picture_count = f->body_count = 0;
        uint64_t times[2] = {0};
        const bool timed = vkGetQueryPoolResults(gpu.device, f->clock, 0, 2, sizeof times, times, sizeof *times, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
        pthread_mutex_lock(&viz.lock);
        for (int which = 0; which < COPIES; which++) {
            if (f->place[which] < 0) continue;
            viz.shown[which] = f->place[which];
            viz.serial[which]++;
            f->place[which] = -1;
        }
        if (timed) {
            // Queued frames overlap on the card's clock; count only the time since the last one ended.
            const uint64_t start = MAX(times[0], viz.gpu_end);
            const float took = times[1] > start ? (float)((double)(times[1] - start) * viz.tick * 1e-6) : 0.0f;
            viz.gpu_end = times[1];
            if (viz.gpu_count < GPU_SAMPLES) viz.gpu_ms[viz.gpu_count++] = took;
            viz.cue_slow = f->has_cue && took > FRAME_BUDGET * 1000.0f / (float)frame_clock.fps ? viz.cue_slow + 1 : 0;
        }
        pthread_mutex_unlock(&viz.lock);
    }
    return all_done;
}

// Everything one frame's passes share.
typedef struct {
    Flight *flight;
    VkCommandBuffer to;
    Picture *slots[VIZ_SLOTS]; // held by the flight
    float screens;
    float more[MORE_FLOATS]; // of the last VIZ_MORE, and of those before
    uint64_t parts; // of the last VIZ_PARTS
    float stretch[8]; // of the last VIZ_STRETCH
    Deforming deform; // of the last VIZ_DEFORM
    float view[ROOM_FLOATS]; // the room bodies are in now, `ViewSettings` in the shader
    float dark[ROOM_FLOATS]; // the same room as the lamp with a shadow sees it
    bool in_room, shadow_begun; // whether one is in it already, and in the shadow
    // What the next draw reads.
    VkDescriptorBufferInfo constants[PLACES], shapes, others; // `others` are the corners of what a body turns into
    VkDescriptorImageInfo pictures[SIZES], letters, shown;
    Picture *target; // what it goes into
} Frame;

static Picture *keep_for(Flight *f, Picture *p) { // takes over the caller's hold
    if (f->picture_count < MOST_HELD) f->pictures[f->picture_count++] = p;
    return p;
}

static VkDescriptorBufferInfo constants_of(Frame *f, const void *data, size_t size) {
    const size_t room = (MAX(size, SLOT) + viz.slot - 1) / viz.slot * viz.slot;
    if (f->flight->used + room > f->flight->constants.size) f->flight->used = 0; // cannot happen with what Blood sends
    const size_t at = f->flight->used;
    f->flight->used += room;
    uint8_t *to = (uint8_t *)f->flight->constants.mapped + at;
    memcpy(to, data, size);
    if (size < SLOT) memset(to + size, 0, SLOT - size);
    return (VkDescriptorBufferInfo){f->flight->constants.buffer, at, MAX(size, SLOT)};
}
static void set_constants(Frame *f, int place, const void *data, size_t size) { f->constants[place] = constants_of(f, data, size); }

// Shaders count frames of a sixtieth of a second, so what flickers and flows does so as fast at any rate.
static uint32_t frame_of_60(void) { return (uint32_t)((uint64_t)viz.frame * 60 / frame_clock.fps); }

static void set_draw(Frame *f, uint32_t first, uint32_t from, uint32_t anew) { set_constants(f, DRAW_PLACE, (uint32_t[4]){frame_of_60(), first, from, anew}, 16); }

static VkDescriptorImageInfo reading(const Picture *p) { return (VkDescriptorImageInfo){.imageView = p->view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}; }

// What is drawn into cannot be read at the same time, and reads as empty.
static void read_picture(Frame *f, uint32_t place, const Picture *p) { f->pictures[place] = reading(p == f->target ? viz.clear : p); }

static void set_viewport(VkCommandBuffer to, float x, float y, float width, float height) {
    // Upside down, as Direct3D counts upwards where Vulkan counts down.
    vkCmdSetViewport(to, 0, 1, &(VkViewport){x, y + height, width, -height, 0.0f, 1.0f});
}

static void begin_rendering(VkCommandBuffer to, VkImageView view, uint32_t width, uint32_t height, bool clear) {
    const VkRenderingAttachmentInfo color = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    vkCmdBeginRendering(to, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {width, height}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color});
    set_viewport(to, 0, 0, (float)width, (float)height);
    vkCmdSetScissor(to, 0, 1, &(VkRect2D){.extent = {width, height}});
}

// Without `clear` every pixel has to be drawn, as what was there is gone either way.
static void begin_on(Frame *f, Picture *target, bool clear) {
    f->target = target;
    target->fresh = false;
    image_barrier(f->to, target->image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_rendering(f->to, target->target, target->width, target->height, clear);
}

static void end_on(Frame *f) {
    vkCmdEndRendering(f->to);
    image_barrier(f->to, f->target->image, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    f->target = NULL;
}

static VkWriteDescriptorSet write_of(uint32_t at, VkDescriptorType kind, uint32_t count, const VkDescriptorImageInfo *pictures, const VkDescriptorBufferInfo *buffer) {
    return (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = at, .descriptorCount = count, .descriptorType = kind, .pImageInfo = pictures, .pBufferInfo = buffer};
}

static void push_all(Frame *f, VkPipelineBindPoint point, const VkDescriptorBufferInfo *moving) {
    VkWriteDescriptorSet all[PLACES + 6];
    uint32_t count = 0;
    for (uint32_t i = 0; i < PLACES; i++) all[count++] = write_of(i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL, &f->constants[i]);
    all[count++] = write_of(AT_SHAPES, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL, &f->shapes);
    all[count++] = write_of(AT_OTHERS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL, &f->others);
    all[count++] = write_of(AT_SIZES, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SIZES, f->pictures, NULL);
    all[count++] = write_of(AT_LETTERS, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, &f->letters, NULL);
    all[count++] = write_of(AT_SHOWN, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, &f->shown, NULL);
    if (moving) all[count++] = write_of(AT_MOVING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL, moving);
    viz.push(f->to, point, viz.layout, 0, count, all);
}

static void draw(Frame *f, int pipeline, uint32_t corners, uint32_t copies) {
    push_all(f, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL);
    vkCmdBindPipeline(f->to, VK_PIPELINE_BIND_POINT_GRAPHICS, viz.pipelines[pipeline]);
    vkCmdDraw(f->to, corners, copies, 0, 0);
}

static void draw_screen(Frame *f, int fragment) { draw(f, fragment, 3, 1); }

// For the output's window, which draws on its own thread.
void show_picture(VkCommandBuffer to, VkPipeline pipeline, const Picture *p) {
    VkDescriptorImageInfo pictures[SIZES];
    for (int i = 0; i < SIZES; i++) pictures[i] = reading(p);
    const VkWriteDescriptorSet one = write_of(AT_SIZES, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SIZES, pictures, NULL);
    vkCmdBindPipeline(to, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    viz.push(to, VK_PIPELINE_BIND_POINT_GRAPHICS, viz.layout, 0, 1, &one);
    vkCmdDraw(to, 3, 1, 0, 0);
}

static bool make_picture(uint32_t index) {
    viz.picture_used[index] = viz.frame;
    if (!viz.pictures[index]) viz.pictures[index] = picture_make(SCENE_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    return viz.pictures[index];
}

// Broken numbers would spread through trails and bloom forever, so those shapes go.
static void check_shapes(VizShape *to, const VizShape *shapes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const VizShape *s = &shapes[i];
        const float *f = &s->x;
        float zero = 0.0f;
        for (int k = 0; k < 15; k++) zero += f[k] * 0.0f;
        to[i] = zero != 0.0f || s->kind > 6 || s->w <= 0.0f || s->h <= 0.0f ? (VizShape){0} : *s;
    }
}

// Draws the shapes in order, in runs that are quads or hollow bands and show one picture at most.
static void draw_shapes(Frame *f, const VizPass *pass, Picture *target, const VizShape *given) {
    enum { NO_PICTURE = VIZ_SLOTS };
    begin_on(f, target, true);
    const VizShape *shapes = given + pass->first;
    float area = 0.0f;
    uint32_t made = 0, start = 0, picture = NO_PICTURE;
    bool band = false;
    for (uint32_t i = 0; i <= pass->count; i++) {
        bool is_band = false;
        uint32_t wanted = NO_PICTURE;
        if (i < pass->count) {
            const VizShape *s = &shapes[i];
            const float reach = s->stroke * 0.5f + s->glowing + 1.0f;
            const bool round = s->kind == 0 || (s->kind >= 2 && s->kind <= 4);
            is_band = made < MAX_BANDS - 1 && round && s->stroke > 0.0f && s->w > 3.0f * reach && s->w > 40.0f;
            // What is broken is not drawn.
            const float covers = is_band ? 12.6f * s->w * reach : 4.0f * (s->w + reach) * (s->h + reach);
            if (isfinite(covers)) area += covers;
            if (s->kind == 6) wanted = s->detail > 0.0f ? MIN((uint32_t)MIN(s->detail, (float)VIZ_SLOTS), VIZ_SLOTS - 1) : 0;
            const bool fits = is_band == band && (wanted == NO_PICTURE || picture == NO_PICTURE || wanted == picture);
            if (fits || i == start) {
                band = is_band;
                if (wanted != NO_PICTURE) picture = wanted;
                continue;
            }
        }
        if (i > start) {
            // A picture cannot be read while it is drawn into.
            f->shown = reading(picture == NO_PICTURE || picture == pass->target ? viz.clear : f->slots[picture]);
            set_draw(f, pass->first + start, 0, 0);
            draw(f, band ? DRAW_BANDS : DRAW_SHAPES, band ? 2 * (BAND_SEGMENTS + 1) : 4, i - start);
            made++;
        }
        start = i;
        band = is_band;
        picture = wanted;
    }
    end_on(f);
    f->screens += area / ((float)CANVAS_WIDTH * CANVAS_HEIGHT);
}

static void shrink(Frame *f, const Picture *from, int levels) {
    for (int i = 0; i < levels; i++) {
        begin_on(f, viz.bloom[i], false);
        read_picture(f, 0, from);
        draw_screen(f, SHRINK);
        end_on(f);
        from = viz.bloom[i];
    }
}

// Settings: seconds, seconds since the last frame, share of the full size.
static void run_shader(Frame *f, const VizPass *pass, Picture *target) {
    const Shader *shader = pass->first < VIZ_SHADERS ? f->flight->shaders[pass->first] : NULL;
    double scale = shader ? MIN(MAX(pass->set[2], 0.05), 1.0) : 1.0;
    if (scale < 1.0 && !viz.low && !(viz.low = picture_make(SCENE_FORMAT, target->width, target->height, FOR_DRAWING, NULL, 0))) scale = 1.0;
    const double width = round(target->width * scale), height = round(target->height * scale);
    begin_on(f, scale < 1.0 ? viz.low : target, true);
    if (shader) {
        set_viewport(f->to, 0, 0, (float)width, (float)height);
        VizFrame uniforms = {
            .resolution = {(float)width, (float)height, 1.0f, 0.0f},
            .time = pass->set[0],
            .time_delta = pass->set[1],
            .frame = (int32_t)viz.frame,
            .sample_rate = 48000.0f,
        };
        // Channel 0 is the picture that comes in, or else what Shadertoy gives for music. With both that goes to channel 1.
        const Picture *heard = viz.sound[pass->second ? MIN(pass->second, VIZ_EARS) - 1 : 0];
        VkDescriptorImageInfo channels[VIZ_CHANNELS];
        VkWriteDescriptorSet all[VIZ_CHANNELS + 1];
        for (uint32_t i = 0; i < VIZ_CHANNELS; i++) {
            const Picture *channel = i == 0 ? pass->count ? f->slots[pass->source] : heard : i == 1 && pass->count && pass->second ? heard : viz.black;
            if (channel == target) channel = viz.black;
            uniforms.channel_resolution[i][0] = (float)channel->width;
            uniforms.channel_resolution[i][1] = (float)channel->height;
            uniforms.channel_resolution[i][2] = 1.0f;
            channels[i] = reading(channel);
            all[i] = write_of(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, &channels[i], NULL);
        }
        const VkDescriptorBufferInfo given = constants_of(f, &uniforms, sizeof uniforms);
        all[VIZ_CHANNELS] = write_of(VIZ_UNIFORM_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL, &given);
        vkCmdBindPipeline(f->to, VK_PIPELINE_BIND_POINT_GRAPHICS, shader->pipeline);
        viz.push(f->to, VK_PIPELINE_BIND_POINT_GRAPHICS, viz.shader_layout, 0, COUNT(all), all);
        vkCmdDraw(f->to, 3, 1, 0, 0);
    }
    end_on(f);
    if (scale == 1.0) return;
    begin_on(f, target, false);
    set_constants(f, SET_PLACE, (float[2]){(float)(width / target->width), (float)(height / target->height)}, 8);
    read_picture(f, 0, viz.low);
    draw_screen(f, STRETCH);
    end_on(f);
}

// Settings: how many, how fast they start, push, swirl, currents, fall, seconds of life, seconds since the last frame.
static void stir(Frame *f, const VizPass *pass) {
    if (pass->first >= VIZ_CLOUDS) return;
    Buffer *cloud = &viz.clouds[pass->first];
    const bool anew = pass->second || !cloud->buffer;
    if (!cloud->buffer && !buffer_make(cloud, VIZ_CLOUD_SIZE * sizeof(VizSpark), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, ON_CARD)) return;
    set_constants(f, SET_PLACE, pass->set, sizeof pass->set);
    set_draw(f, 0, pass->count, anew);
    read_picture(f, 0, f->slots[pass->source]);
    memory_barrier(f->to);
    push_all(f, VK_PIPELINE_BIND_POINT_COMPUTE, &(VkDescriptorBufferInfo){cloud->buffer, 0, VK_WHOLE_SIZE});
    vkCmdBindPipeline(f->to, VK_PIPELINE_BIND_POINT_COMPUTE, viz.stir);
    vkCmdDispatch(f->to, (VIZ_CLOUD_SIZE + 63) / 64, 1, 1);
    memory_barrier(f->to);
}

// Settings: size, hue, colour, light, and 1 for the colours of the drawing they come from.
static void draw_sparks(Frame *f, const VizPass *pass, Picture *target) {
    begin_on(f, target, true);
    if (pass->first < VIZ_CLOUDS && viz.clouds[pass->first].buffer) {
        const VkDescriptorBufferInfo shapes = f->shapes;
        set_constants(f, SET_PLACE, pass->set, sizeof pass->set);
        f->shapes = (VkDescriptorBufferInfo){viz.clouds[pass->first].buffer, 0, VK_WHOLE_SIZE};
        draw(f, DRAW_SPARKS, 4, VIZ_CLOUD_SIZE);
        f->shapes = shapes;
    }
    end_on(f);
}

static bool make_many(void) {
    if (viz.many_depth.view) return true;
    const bool ok = make_image(SCENE_FORMAT, viz.width, viz.height, 1, SOLID_SAMPLES, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &viz.many.image, &viz.many.memory)
                 && (viz.many.view = make_view(viz.many.image, SCENE_FORMAT, 1))
                 && make_image(DEPTH_FORMAT, viz.width, viz.height, 1, SOLID_SAMPLES, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &viz.many_depth.image, &viz.many_depth.memory)
                 && (viz.many_depth.view = make_view(viz.many_depth.image, DEPTH_FORMAT, 1));
    if (!ok) free_many();
    return ok;
}

// Hands the bones of a model at this moment to the shader, and says whether it has any. The pose is `at` floats into
// what came before.
static bool put_bones(Frame *f, const Body *body, const VizPass *pass, int at, const Body *other) {
    static const float still[8] = {-1, 0, -1};
    static float bones[ALL_BONES * BONE_FLOATS]; // only one thread draws
    if (!all_bones(body ? body->model : NULL, pass->second & HAS_POSE ? f->more + at : still, other ? other->model : NULL, f->deform.has_pose ? f->deform.pose : still, bones)) return false;
    set_constants(f, BONE_PLACE, bones, sizeof bones);
    return true;
}

// What a body turns into, if anything, for the vertices to read.
static const Body *put_deform(Frame *f, const VizPass *pass, float *set) {
    if (!(pass->second & DEFORMED)) return NULL;
    set_deform(set, &f->deform);
    if (set[DEFORM_AT + 15] <= 0 || f->deform.other == UINT32_MAX || f->flight->body_count >= MOST_HELD) return NULL;
    Body *other = body_hold(f->deform.other);
    if (!other) return NULL;
    f->flight->bodies[f->flight->body_count++] = other;
    f->others = (VkDescriptorBufferInfo){other->buffer.buffer, 0, VK_WHOLE_SIZE};
    return other;
}

// Begins the shadow of a lamp anew.
static void begin_shadow(Frame *f, const VizPass *pass) {
    if (!viz.shadow.view) {
        const bool ok = make_image(DEPTH_FORMAT, SHADOW_SIZE, SHADOW_SIZE, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &viz.shadow.image, &viz.shadow.memory)
                     && (viz.shadow.view = make_view(viz.shadow.image, DEPTH_FORMAT, 1));
        if (!ok) return free_shadow();
    }
    room_from_lamp(f->dark, pass->set, f->more);
    memcpy(f->view + SHADOW_AT, f->more + 8, 8 * sizeof(float));
    memcpy(f->view + SHADOW_AT + 8, f->more, 8 * sizeof(float));
    f->shadow_begun = false;
}

// Draws how far a body is from the lamp, and nothing else.
static void draw_shadow(Frame *f, const VizPass *pass) {
    if (f->view[SHADOW_LAMP] < 0) return;
    Body *body = f->flight->body_count < MOST_HELD ? body_hold(pass->first) : NULL;
    if (body) f->flight->bodies[f->flight->body_count++] = body;
    const bool goes_on = f->shadow_begun;
    f->shadow_begun = true;
    barrier_for(f->to, viz.shadow.image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, goes_on ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo depth = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = viz.shadow.view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = goes_on ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil.depth = 1.0f,
    };
    vkCmdBeginRendering(f->to, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {SHADOW_SIZE, SHADOW_SIZE}, .layerCount = 1, .pDepthAttachment = &depth});
    if (body && pass->count > 0) {
        float set[BODY_FLOATS] = {0};
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, f->stretch);
        const Body *other = put_deform(f, pass, set);
        set[IS_POSED] = (float)put_bones(f, body, pass, 8, other);
        const uint32_t corners = set_share(set, 0, body->corners, body->corners, other ? other->corners : 0);
        set_picture(set, pass->second, f->view);
        memcpy(f->dark + PLACE_AT, f->more, sizeof pass->set);
        if (set[AS_PICTURE] > 0) read_picture(f, 0, f->slots[pass->source]);
        set_viewport(f->to, 0, 0, SHADOW_SIZE, SHADOW_SIZE);
        vkCmdSetScissor(f->to, 0, 1, &(VkRect2D){.extent = {SHADOW_SIZE, SHADOW_SIZE}});
        set_constants(f, SET_PLACE, set, sizeof set);
        set_constants(f, MORE_PLACE, f->dark, sizeof f->dark);
        set_draw(f, 0, 0, 0);
        const VkDescriptorBufferInfo shapes = f->shapes;
        f->shapes = (VkDescriptorBufferInfo){body->buffer.buffer, 0, VK_WHOLE_SIZE};
        draw(f, set[AS_PICTURE] > 0 ? DRAW_CUTOUT : DRAW_SHADOW, corners, pass->count);
        f->shapes = f->others = shapes;
    }
    vkCmdEndRendering(f->to);
    barrier_for(f->to, viz.shadow.image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// The settings are `ViewSettings` in the shader, gathered from the passes before. Its own: hue, rainbow, colour, light, width of the lines, look, how many, stagger.
static bool make_skins(void) {
    if (viz.skin_depth.view) return true;
    for (int i = 0; i < 2; i++) if (!viz.skins[i]) viz.skins[i] = picture_make(SCENE_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    const bool ok = viz.skins[0] && viz.skins[1] && make_image(DEPTH_FORMAT, viz.width, viz.height, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &viz.skin_depth.image, &viz.skin_depth.memory)
                 && (viz.skin_depth.view = make_view(viz.skin_depth.image, DEPTH_FORMAT, 1));
    if (!ok) free_skins();
    return ok;
}

// Lets a shader, by its place in `target`, paint the body that comes next, as the camera sees it.
static void draw_skin(Frame *f, const VizPass *pass) {
    if (!make_skins()) return;
    Body *body = f->flight->body_count < MOST_HELD ? body_hold(pass->first) : NULL;
    if (body) f->flight->bodies[f->flight->body_count++] = body;
    const Shader *shader = pass->target < VIZ_SHADERS ? f->flight->shaders[pass->target] : NULL;
    VkRenderingAttachmentInfo colors[2];
    for (int i = 0; i < 2; i++) {
        viz.skins[i]->fresh = false;
        image_barrier(f->to, viz.skins[i]->image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        colors[i] = (VkRenderingAttachmentInfo){
            VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = viz.skins[i]->target, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
    }
    barrier_for(f->to, viz.skin_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo depth = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = viz.skin_depth.view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .clearValue.depthStencil.depth = 1.0f,
    };
    vkCmdBeginRendering(f->to, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {viz.width, viz.height}, .layerCount = 1, .colorAttachmentCount = 2, .pColorAttachments = colors, .pDepthAttachment = &depth});
    if (body && shader && pass->count > 0) {
        float set[BODY_FLOATS] = {0}, skin[SKIN_FLOATS];
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, f->stretch);
        const Body *other = put_deform(f, pass, set);
        set[IS_POSED] = (float)put_bones(f, body, pass, SKIN_POSE, other);
        memcpy(f->view + PLACE_AT, f->more, sizeof pass->set);
        set_viewport(f->to, 0, 0, (float)viz.width, (float)viz.height);
        vkCmdSetScissor(f->to, 0, 1, &(VkRect2D){.extent = {viz.width, viz.height}});
        set_constants(f, MORE_PLACE, f->view, sizeof f->view);
        vkCmdBindPipeline(f->to, VK_PIPELINE_BIND_POINT_GRAPHICS, shader->pipeline);
        const VkDescriptorBufferInfo corners = {body->buffer.buffer, 0, VK_WHOLE_SIZE};
        const bool taken = pass->second & 1;
        const Model *model = !body->model || body->model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body->model;
        for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
            const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(f->parts >> part->material & 1)) continue;
            set_skin(skin, body->model, part, set, f->more + 8, taken);
            const uint32_t drawn = set_share(set, part ? part->first : 0, part ? part->count : body->corners, body->corners, other ? other->corners : 0);
            set_constants(f, SET_PLACE, set, sizeof set);
            set_draw(f, part ? part->first : 0, 0, 0);
            const VkDescriptorBufferInfo given = constants_of(f, skin, sizeof skin);
            const VkDescriptorImageInfo picture = reading(taken ? f->slots[pass->source] : skin[SKIN_HAS] > 0 ? body->textures[part->textures[OF_COLOR]] : viz.black);
            VkWriteDescriptorSet all[PLACES + 4];
            uint32_t count = 0;
            for (uint32_t k = 0; k < PLACES; k++) all[count++] = write_of(k, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL, &f->constants[k]);
            all[count++] = write_of(AT_SHAPES, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL, &corners);
            all[count++] = write_of(AT_OTHERS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, NULL, &f->others);
            all[count++] = write_of(SKIN_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, NULL, &given);
            all[count++] = write_of(SKIN_BINDING + 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, &picture, NULL);
            viz.push(f->to, VK_PIPELINE_BIND_POINT_GRAPHICS, viz.skin_layout, 0, count, all);
            vkCmdDraw(f->to, drawn, pass->count, 0, 0);
        }
        f->others = f->shapes;
    }
    vkCmdEndRendering(f->to);
    for (int i = 0; i < 2; i++) image_barrier(f->to, viz.skins[i]->image, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void draw_solids(Frame *f, const VizPass *pass, Picture *target) {
    Body *body = f->flight->body_count < MOST_HELD ? body_hold(pass->first) : NULL;
    if (body) f->flight->bodies[f->flight->body_count++] = body;
    if (!make_many()) {
        begin_on(f, target, true);
        end_on(f);
        return;
    }
    float set[BODY_FLOATS] = {0};
    memcpy(set, pass->set, sizeof pass->set);
    set[IS_TAKEN] = (float)(pass->second & 1);
    set[PIXEL_IN_POINTS] = (float)CANVAS_HEIGHT / (float)viz.height;
    set[ARRANGED] = (float)(pass->second >> 2 & 7);
    set_stretch(set, pass->second, f->stretch);
    set_picture(set, pass->second, f->view);
    set[PAINTED] = pass->second & IS_PAINTED && viz.skin_depth.view ? 1 : 0;
    memcpy(f->view + PLACE_AT, f->more, sizeof pass->set);
    memcpy(f->view + MATERIAL_AT, f->more + 8, 7 * sizeof(float));
    const bool goes_on = f->in_room, last = pass->second & 2;
    f->in_room = true;
    // Lines and clear bodies hide nothing behind them.
    const bool lines_only = pass->set[5] == 1.0f || is_clear(f->view);
    f->target = target;
    target->fresh = false;
    image_barrier(f->to, target->image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    image_barrier(f->to, viz.many.image, 1, goes_on ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier_for(f->to, viz.many_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, goes_on ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo color = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = viz.many.view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .resolveMode = last ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE, .resolveImageView = last ? target->target : VK_NULL_HANDLE, .resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = goes_on ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = last ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingAttachmentInfo depth = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = viz.many_depth.view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = goes_on ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = last ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil.depth = 1.0f,
    };
    vkCmdBeginRendering(f->to, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {viz.width, viz.height}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth});
    set_viewport(f->to, 0, 0, (float)viz.width, (float)viz.height);
    vkCmdSetScissor(f->to, 0, 1, &(VkRect2D){.extent = {viz.width, viz.height}});
    set_constants(f, MORE_PLACE, f->view, sizeof f->view);
    read_picture(f, 0, f->slots[pass->source]);
    if (f->view[SHADOW_LAMP] >= 0) read_picture(f, 1, &viz.shadow);
    if (set[PAINTED] > 0) for (uint32_t i = 0; i < 2; i++) read_picture(f, 5 + i, viz.skins[i]);
    const VkDescriptorBufferInfo shapes = f->shapes;
    if (body && pass->count > 0) {
        f->shapes = (VkDescriptorBufferInfo){body->buffer.buffer, 0, VK_WHOLE_SIZE};
        const Body *other = put_deform(f, pass, set);
        set[IS_POSED] = (float)put_bones(f, body, pass, 16, other);
        const Model *model = !body->model || body->model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body->model;
        // Glass and the like after what one sees through it.
        for (int clear = 0; clear < (model || set[AS_PICTURE] > 0 ? 2 : 1); clear++) {
            set[PART_OF_PICTURE] = (float)(clear + 1);
            for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
                const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(f->parts >> part->material & 1)) continue;
                if (part && (part->clear != (clear == 1) || (pass->second & SOME_PARTS && !(f->parts >> part->material & 1)))) continue;
                if (part) {
                    set_part(set, part, set[IS_TAKEN] > 0);
                    for (int k = 0; k < KINDS_OF_TEXTURE; k++) if (part->textures[k] >= 0 && (k != OF_COLOR || set[IS_TAKEN] == 0)) read_picture(f, k == OF_COLOR ? 0 : (uint32_t)k + 1, body->textures[part->textures[k]]);
                }
                const uint32_t corners = set_share(set, part ? part->first : 0, part ? part->count : body->corners, body->corners, other ? other->corners : 0);
                set_constants(f, SET_PLACE, set, sizeof set);
                set_draw(f, part ? part->first : 0, 0, 0);
                draw(f, lines_only || clear ? DRAW_LINES : DRAW_SOLIDS, corners, pass->count);
            }
        }
        // The pictures of a model may be gone before the next pass.
        for (uint32_t i = 2; i < SIZES; i++) read_picture(f, i, viz.clear);
        f->shapes = f->others = shapes;
    }
    read_picture(f, 1, viz.clear);
    end_on(f);
}

static void run_pass(Frame *f, const VizPass *pass, const VizShape *shapes) {
    const bool finishing = pass->kind == VIZ_FINISH;
    if (pass->kind >= VIZ_KINDS || pass->source >= VIZ_SLOTS || (pass->second >= VIZ_SLOTS && pass->kind != VIZ_SOLID && pass->kind != VIZ_SKIN && pass->kind != VIZ_SHADE)) return;
    if (finishing && pass->target && !(pass->target == 1 ? viz.cue : viz.room)) return;
    if (pass->kind == VIZ_STIR) return stir(f, pass);
    if (pass->kind == VIZ_MORE) {
        memmove(f->more + 8, f->more, sizeof f->more - sizeof pass->set);
        memcpy(f->more, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_SPACE) {
        memcpy(f->view, pass->set, sizeof pass->set);
        memcpy(f->view + 8, f->more, sizeof pass->set);
        f->view[LAMP_COUNT] = 0;
        f->view[SHADOW_LAMP] = -1;
        f->in_room = false;
        return;
    }
    if (pass->kind == VIZ_LAMP) {
        const int n = (int)f->view[LAMP_COUNT];
        if (n >= MOST_LAMPS) return;
        memcpy(f->view + LAMPS + n * 16, pass->set, sizeof pass->set);
        memcpy(f->view + LAMPS + n * 16 + 8, f->more, sizeof pass->set);
        f->view[LAMP_COUNT] = (float)(n + 1);
        return;
    }
    if (pass->kind == VIZ_DARK) return begin_shadow(f, pass);
    if (pass->kind == VIZ_PARTS) {
        f->parts = pass->first | (uint64_t)pass->count << 32;
        return;
    }
    if (pass->kind == VIZ_STRETCH) {
        memcpy(f->stretch, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_DEFORM) {
        take_deform(&f->deform, pass, f->more);
        return;
    }
    if (pass->kind == VIZ_SHADE) return draw_shadow(f, pass);
    if (pass->kind == VIZ_SKIN) return draw_skin(f, pass);
    if (!finishing && (pass->target < VIZ_FIRST_PICTURE || pass->target >= VIZ_SLOTS)) return;
    Picture *target = finishing ? (pass->target == 1 ? viz.cue : pass->target ? viz.room : viz.target) : viz.pictures[pass->target - VIZ_FIRST_PICTURE];
    if (pass->kind == VIZ_DRAW) return draw_shapes(f, pass, target, shapes);
    if (pass->kind == VIZ_SHADER) return run_shader(f, pass, target);
    if (pass->kind == VIZ_SPARKS) return draw_sparks(f, pass, target);
    if (pass->kind == VIZ_SOLID) return draw_solids(f, pass, target);

    const Picture *source = f->slots[pass->source], *second = f->slots[pass->second];
    // These also read smaller copies of the picture.
    const bool in_cells = pass->kind == VIZ_PIXELATE || pass->kind == VIZ_HALFTONE || pass->kind == VIZ_ASCII;
    const bool soft = pass->kind == VIZ_GLOW || pass->kind == VIZ_BLUR || pass->kind == VIZ_RAYS || in_cells;
    // The same count as in `mean` in scene.hlsl.
    const int copies = in_cells ? (int)MIN(MAX(floorf(log2f(MAX(pass->set[0], 1.0f) * 0.25f)), 0.0f), (float)BLOOM_LEVELS)
                     : pass->kind == VIZ_RAYS ? 2 : pass->kind == VIZ_GLOW ? GLOW_LEVELS : BLOOM_LEVELS;
    if (soft) shrink(f, source, copies);
    begin_on(f, target, false);
    set_constants(f, SET_PLACE, pass->set, sizeof pass->set);
    if (pass->kind == VIZ_TUNNEL) set_constants(f, MORE_PLACE, f->more, sizeof pass->set);
    set_draw(f, 0, 0, 0);
    read_picture(f, 0, source);
    if (soft) for (uint32_t i = 0; i < BLOOM_LEVELS; i++) read_picture(f, i + 1, viz.bloom[i]);
    else read_picture(f, 1, second);
    draw_screen(f, (int)pass->kind);
    end_on(f);
}

// The picture Shadertoy shaders expect of music: pitches in the first row, the wave in the second.
static void write_sound(Frame *f, int ear, const float *sound, size_t len) {
    const size_t from = (size_t)ear * SOUND_WIDTH * 2;
    uint8_t *rows = (uint8_t *)f->flight->sound.mapped + from;
    Picture *to = viz.sound[ear];
    memset(rows, 0, SOUND_WIDTH * 2);
    if (len >= VIZ_BARS + VIZ_WAVE) {
        for (int x = 0; x < SOUND_WIDTH; x++) {
            const float at = (float)x / SOUND_WIDTH * (VIZ_BARS - 1), part = at - floorf(at);
            const float bar = sound[(int)at] * (1.0f - part) + sound[(int)at + 1] * part;
            rows[x] = (uint8_t)(MIN(MAX(bar, 0.0f), 1.0f) * 255.0f);
            rows[SOUND_WIDTH + x] = (uint8_t)(MIN(MAX(sound[VIZ_BARS + x * VIZ_WAVE / SOUND_WIDTH] * 0.5f + 0.5f, 0.0f), 1.0f) * 255.0f);
        }
    }
    to->fresh = false;
    image_barrier(f->to, to->image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkBufferImageCopy whole = {.bufferOffset = from, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {SOUND_WIDTH, 2, 1}};
    vkCmdCopyBufferToImage(f->to, f->flight->sound.buffer, to->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole);
    image_barrier(f->to, to->image, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// A copy nobody looks at now, -1 when there is none. With the lock held.
static int free_place(int which) {
    for (int i = 0; i < PREVIEWS; i++) {
        const Copy *c = &viz.copies[which][i];
        // Frames on their way and the output's window hold theirs.
        if (c->picture && i != viz.shown[which] && i != viz.reading[which] && atomic_load(&c->picture->held) == 1) return i;
    }
    return -1;
}

// Copies a finished picture for the windows, which get to see it once the card is done.
static void copy_preview(Frame *f, const Picture *from, int which) {
    pthread_mutex_lock(&viz.lock);
    const int place = free_place(which);
    Picture *target = place < 0 ? NULL : picture_hold(viz.copies[which][place].picture);
    const VkBuffer pixels = place < 0 ? VK_NULL_HANDLE : viz.copies[which][place].pixels.buffer;
    pthread_mutex_unlock(&viz.lock);
    if (!target) return;
    if (which == FOR_SCREEN && target->height != from->height) {
        // From before the output changed its size: its window asks for new ones by itself.
        picture_drop(target);
        screen_stop_copies();
        for (int i = 0; i < FRAMES_IN_FLIGHT; i++) viz.flights[i].place[FOR_SCREEN] = -1;
        return;
    }
    keep_for(f->flight, target);
    f->flight->place[which] = place;
    begin_on(f, target, false);
    read_picture(f, 0, from);
    draw_screen(f, which == FOR_SCREEN ? SHOW : DRAW_PANE);
    end_on(f);
    if (!pixels) return;
    image_barrier(f->to, target->image, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {target->width, target->height, 1}};
    vkCmdCopyImageToBuffer(f->to, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pixels, 1, &whole);
    image_barrier(f->to, target->image, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static bool draw_frame(const VizShape *shapes, size_t shape_count, const VizPass *passes, size_t pass_count, const float *sound, size_t sound_len) {
    static uint64_t sent; // counts the frames, as `gpu.finished` does
    collect();
    Flight *flight = &viz.flights[viz.frame % FRAMES_IN_FLIGHT];
    if (flight->busy) return false;
    bool has_cue = false, has_room = false;
    for (size_t i = 0; i < pass_count; i++) {
        if (passes[i].kind == VIZ_FINISH && passes[i].target) *(passes[i].target == 1 ? &has_cue : &has_room) = true;
        const uint32_t slots[3] = {passes[i].target, passes[i].source, passes[i].second};
        for (int k = 0; k < 3; k++) {
            if (slots[k] >= VIZ_FIRST_PICTURE && slots[k] < VIZ_SLOTS && !make_picture(slots[k] - VIZ_FIRST_PICTURE)) {
                atomic_fetch_add(&gpu_errors, 1);
                return false;
            }
        }
    }
    if (has_cue && !viz.cue) viz.cue = picture_make(SCREEN_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    has_cue = has_cue && viz.cue;
    if (has_room && !viz.room) viz.room = picture_make(SCREEN_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    has_room = has_room && viz.room;

    vkResetCommandPool(gpu.device, flight->pool, 0);
    flight->used = 0;
    static Frame frame; // large, and only this thread draws
    frame = (Frame){.flight = flight, .to = flight->commands};
    vkBeginCommandBuffer(frame.to, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT});
    vkCmdResetQueryPool(frame.to, flight->clock, 0, 2);
    vkCmdWriteTimestamp2(frame.to, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, flight->clock, 0);
    memory_barrier(frame.to); // what the frame before left behind

    for (int e = 0; e < VIZ_EARS; e++) {
        const size_t at = (size_t)e * (VIZ_BARS + VIZ_WAVE);
        // A picture has to have something in it before a shader may read it.
        if (e == 0 || at < sound_len) write_sound(&frame, e, sound + at, sound_len - at);
        else if (viz.sound[e]->fresh) write_sound(&frame, e, NULL, 0);
    }
    if (shape_count > viz.max_shapes) shape_count = viz.max_shapes;
    check_shapes(flight->shapes.mapped, shapes, shape_count);
    pthread_mutex_lock(&viz.lock);
    for (int i = 0; i < VIZ_SHADERS; i++) {
        flight->shaders[i] = viz.shaders[i];
        if (viz.shaders[i]) atomic_fetch_add(&viz.shaders[i]->held, 1);
    }
    for (int i = 0; i < VIZ_IMAGES; i++) frame.slots[i] = keep_for(flight, picture_hold(viz.images[i] ? viz.images[i] : viz.clear));
    pthread_mutex_unlock(&viz.lock);
    for (int i = 0; i < VIZ_MEDIA; i++) {
        Picture *p = media_picture(i);
        frame.slots[VIZ_IMAGES + i] = keep_for(flight, p ? p : picture_hold(viz.clear));
    }
    for (int i = 0; i < VIZ_PICTURES; i++) {
        // Memory of effects that are long gone goes back.
        if (viz.frame - viz.picture_used[i] > PICTURE_LIFE) picture_swap(&viz.pictures[i], NULL);
        if (viz.pictures[i]) settle(frame.to, viz.pictures[i]);
        frame.slots[VIZ_FIRST_PICTURE + i] = keep_for(flight, picture_hold(viz.pictures[i] ? viz.pictures[i] : viz.clear));
    }
    for (int i = 0; i < BLOOM_LEVELS; i++) settle(frame.to, viz.bloom[i]);
    settle(frame.to, viz.target);
    if (has_cue) settle(frame.to, viz.cue);
    if (has_room) settle(frame.to, viz.room);

    for (int i = 0; i < PLACES; i++) set_constants(&frame, i, (const float[SLOT / 4]){0}, SLOT);
    for (int i = 0; i < SIZES; i++) frame.pictures[i] = reading(viz.clear);
    frame.letters = reading(viz.letters);
    frame.shown = reading(viz.clear);
    frame.shapes = frame.others = (VkDescriptorBufferInfo){flight->shapes.buffer, 0, VK_WHOLE_SIZE};
    for (size_t i = 0; i < pass_count; i++) {
        if (passes[i].kind != VIZ_DRAW || (size_t)passes[i].first + passes[i].count <= shape_count) run_pass(&frame, &passes[i], shapes);
    }
    copy_preview(&frame, viz.target, OF_OUTPUT);
    copy_preview(&frame, viz.target, FOR_SCREEN);
    if (has_cue) copy_preview(&frame, viz.cue, OF_CUE);
    if (has_room) copy_preview(&frame, viz.room, OF_ROOM);
    flight->done = sent + 1;
    share_frame(frame.to, viz.target, flight->done);
    copy_for_ndi(frame.to, flight);
    memory_barrier(frame.to);
    vkCmdWriteTimestamp2(frame.to, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, flight->clock, 1);
    vkEndCommandBuffer(frame.to);

    const VkCommandBufferSubmitInfo commands = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = frame.to};
    const VkSemaphoreSubmitInfo done = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = gpu.finished, .value = flight->done, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    const VkSubmitInfo2 all = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &commands, .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &done};
    pthread_mutex_lock(&gpu.queue_lock);
    const VkResult result = vkQueueSubmit2(gpu.queue, 1, &all, VK_NULL_HANDLE);
    pthread_mutex_unlock(&gpu.queue_lock);
    if (result != VK_SUCCESS) {
        // It counts as done, so that nobody waits for it.
        atomic_fetch_add(&gpu_errors, 1);
        vkSignalSemaphore(gpu.device, &(VkSemaphoreSignalInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gpu.finished, .value = flight->done});
    }
    sent++;
    share_submitted();
    flight->busy = true;
    flight->has_cue = has_cue;
    viz.frame++;

    pthread_mutex_lock(&viz.lock);
    viz.shape_count = (float)shape_count;
    viz.screens = frame.screens;
    viz.pass_count = (float)pass_count;
    pthread_mutex_unlock(&viz.lock);
    return result == VK_SUCCESS;
}

uint64_t viz_render(const VizShape *shapes, size_t shape_count, const VizPass *passes, size_t pass_count, const float *sound, size_t sound_len) {
    pthread_mutex_lock(&viz.frame_lock);
    const bool drawn = draw_frame(shapes, shape_count, passes, pass_count, sound, sound_len);
    pthread_mutex_unlock(&viz.frame_lock);
    return drawn;
}

void viz_load(float *out, size_t cap) {
    if (cap < 3) return;
    pthread_mutex_lock(&viz.lock);
    out[0] = viz.shape_count;
    out[1] = viz.screens;
    out[2] = viz.pass_count;
    pthread_mutex_unlock(&viz.lock);
}

// --- Copies for the windows ---------------------------------------------------------------

// Makes the copies of one kind if there are none yet.
static bool make_copies(int which, uint32_t width, uint32_t height) {
    pthread_mutex_lock(&viz.lock);
    const bool there = viz.copies[which][0].picture;
    pthread_mutex_unlock(&viz.lock);
    if (there || !gpu.device) return there;
    Copy made[PREVIEWS] = {0};
    bool ok = true;
    for (int i = 0; ok && i < PREVIEWS; i++) {
        ok = (made[i].picture = picture_make(which == FOR_SCREEN ? SCREEN_FORMAT : PANE_FORMAT, width, height, FOR_DRAWING, NULL, 0));
        if (ok && which != FOR_SCREEN) ok = buffer_make(&made[i].pixels, (size_t)width * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, FROM_CARD);
    }
    if (!ok) {
        for (int i = 0; i < PREVIEWS; i++) copy_free(&made[i]);
        return false;
    }
    pthread_mutex_lock(&viz.lock);
    memcpy(viz.copies[which], made, sizeof made);
    viz.shown[which] = -1;
    pthread_mutex_unlock(&viz.lock);
    return true;
}

uint64_t viz_preview_texture(uint32_t which) { return 0; } // macOS only

uint64_t viz_preview_pixels(uint32_t which, uint8_t *out, size_t cap) {
    const size_t bytes = (size_t)VIZ_PANE_WIDTH * VIZ_PANE_HEIGHT * 4;
    if (which > OF_ROOM || cap < bytes || !make_copies((int)which, VIZ_PANE_WIDTH, VIZ_PANE_HEIGHT)) return 0;
    pthread_mutex_lock(&viz.lock);
    const int shown = viz.shown[which];
    const bool new = shown >= 0 && viz.serial[which] != viz.taken[which];
    viz.taken[which] = viz.serial[which];
    if (new) viz.reading[which] = shown; // the render thread leaves it alone until this is done
    pthread_mutex_unlock(&viz.lock);
    if (!new) return 0;
    memcpy(out, viz.copies[which][shown].pixels.mapped, bytes);
    pthread_mutex_lock(&viz.lock);
    viz.reading[which] = -1;
    pthread_mutex_unlock(&viz.lock);
    return 1;
}

Picture *screen_frame(uint64_t *serial) {
    if (!make_copies(FOR_SCREEN, viz.width, viz.height)) return NULL;
    pthread_mutex_lock(&viz.lock);
    const int shown = viz.shown[FOR_SCREEN];
    *serial = viz.serial[FOR_SCREEN];
    Picture *p = shown < 0 ? NULL : picture_hold(viz.copies[FOR_SCREEN][shown].picture);
    pthread_mutex_unlock(&viz.lock);
    return p;
}

void screen_stop_copies(void) {
    pthread_mutex_lock(&viz.lock);
    for (int i = 0; i < PREVIEWS; i++) copy_free(&viz.copies[FOR_SCREEN][i]);
    viz.shown[FOR_SCREEN] = -1;
    pthread_mutex_unlock(&viz.lock);
}

uint64_t viz_snapshot(const uint8_t *path, size_t path_len, uint32_t width) {
    char *file = whole_path(path, path_len);
    if (!file) return 0;
    pthread_mutex_lock(&viz.frame_lock); // the size may change
    Picture *from = picture_hold(viz.target);
    const uint32_t w = from ? from->width : 0, h = from ? from->height : 0;
    Errand *e = from ? errand_begin((size_t)w * h * 4) : NULL;
    bool ok = e;
    if (e) {
        settle(e->commands, from);
        image_barrier(e->commands, from->image, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(e->commands, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->pixels.buffer, 1, &whole);
        image_barrier(e->commands, from->image, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        memory_barrier(e->commands);
        ok = errand_send(e);
    }
    pthread_mutex_unlock(&viz.frame_lock);
    ok = ok && errand_wait(e) && write_picture(e->pixels.mapped, w * 4, w, h, file, width);
    if (!ok) viz_fail("could not write %.*s", (int)path_len, (const char *)path);
    if (e) errand_end(e);
    picture_drop(from);
    free(file);
    return ok;
}

// --- Status -------------------------------------------------------------------------------

uint64_t viz_take_gpu_ms(float *out, size_t cap) {
    pthread_mutex_lock(&viz.lock);
    const size_t count = MIN(viz.gpu_count, cap);
    memcpy(out, viz.gpu_ms, count * sizeof *out);
    viz.gpu_count = 0;
    pthread_mutex_unlock(&viz.lock);
    return count;
}

uint64_t viz_cue_slow(void) {
    pthread_mutex_lock(&viz.lock);
    const uint64_t slow = viz.cue_slow;
    pthread_mutex_unlock(&viz.lock);
    return slow;
}

uint64_t viz_gpu_errors(void) { return atomic_load(&gpu_errors); }
uint64_t viz_has_clients(void) { return share_has_clients(); }
uint64_t viz_thermal_state(void) { return 0; } // each machine counts its heat in another way
void viz_request_stop(void) { atomic_store(&stop_requested, true); }
uint64_t viz_stop_requested(void) { return atomic_load(&stop_requested); }
