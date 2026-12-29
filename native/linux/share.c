// The output as other apps see it: a PipeWire video source, which OBS, browsers and others list as a camera. Those that
// can read the card's memory get the picture without a detour, the others through the processor. Nothing is copied while
// nobody watches. What Syphon is on the Mac and Spout on Windows.
#include "linux.h"

#include <errno.h>
#include <fcntl.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

enum { BUFFERS = 4, MOST_BUFFERS = 16, MOST_LAYOUTS = 64 };

// One picture on its way to the others: on the card, or in memory the card copies to first.
typedef struct {
    Picture *picture; // on the card, and lent to the others
    uint32_t pitch, offset;
    Buffer copy;
    void *shared; // the others' memory
    size_t size;
    int fd;
    uint64_t ready; // the frame it waits for
} Lent;

static struct {
    End end;
    char name[256];
    uint32_t width, height, fps;
    uint64_t layouts[MOST_LAYOUTS]; // how the card can arrange a picture that others read
    uint32_t layout_count;
    // With PipeWire's lock:
    struct spa_video_info_raw agreed; // no size until there is an agreement
    bool on_card, streaming;
    struct pw_buffer *writing; // written down in a frame that is not sent yet
    struct { struct pw_buffer *buffer; uint64_t ready; } queue[MOST_BUFFERS];
    uint32_t queued;
    uint64_t count; // of the pictures sent
    // The thread that hands them over once the card is done:
    pthread_t thread;
    pthread_cond_t more;
    pthread_mutex_t lock;
    bool open, stop, waiting;
} share = {.more = PTHREAD_COND_INITIALIZER, .lock = PTHREAD_MUTEX_INITIALIZER};
static atomic_bool watched;

// --- What we can give -----------------------------------------------------------------------

static const VkFormat FORMAT = VK_FORMAT_B8G8R8A8_UNORM;

static void find_layouts(void) {
    share.layout_count = 0;
    if (!gpu.shares) return;
    VkDrmFormatModifierPropertiesEXT all[256];
    VkDrmFormatModifierPropertiesListEXT list = {VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT, .drmFormatModifierCount = COUNT(all), .pDrmFormatModifierProperties = all};
    vkGetPhysicalDeviceFormatProperties2(gpu.card, FORMAT, &(VkFormatProperties2){VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &list});
    for (uint32_t i = 0; i < list.drmFormatModifierCount && share.layout_count < MOST_LAYOUTS; i++) {
        // Those of several parts are for compressed pictures, which few others can read.
        if (all[i].drmFormatModifierPlaneCount != 1 || !(all[i].drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) continue;
        const VkPhysicalDeviceImageDrmFormatModifierInfoEXT layout = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT, .drmFormatModifier = all[i].drmFormatModifier};
        const VkPhysicalDeviceExternalImageFormatInfo outside = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, .pNext = &layout, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
        const VkPhysicalDeviceImageFormatInfo2 wanted = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = &outside, .format = FORMAT, .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VkExternalImageFormatProperties can = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        if (vkGetPhysicalDeviceImageFormatProperties2(gpu.card, &wanted, &(VkImageFormatProperties2){VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &can}) != VK_SUCCESS) continue;
        if (can.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) share.layouts[share.layout_count++] = all[i].drmFormatModifier;
    }
}

// A format we offer: with `layouts` on the card, or else in plain memory.
static const struct spa_pod *offer(struct spa_pod_builder *b, uint32_t format, const uint64_t *layouts, uint32_t count) {
    struct spa_pod_frame whole, choice;
    spa_pod_builder_push_object(b, &whole, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(format), 0);
    if (count == 1) {
        spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
        spa_pod_builder_long(b, (int64_t)layouts[0]);
    } else if (count > 1) {
        spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
        spa_pod_builder_push_choice(b, &choice, SPA_CHOICE_Enum, 0);
        for (uint32_t i = 0; i <= count; i++) spa_pod_builder_long(b, (int64_t)layouts[i ? i - 1 : 0]); // the first is the default
        spa_pod_builder_pop(b, &choice);
    }
    spa_pod_builder_add(b,
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&SPA_RECTANGLE(share.width, share.height)),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(share.fps, 1)), // one rate, as cameras have: OBS passes by a range
        SPA_FORMAT_VIDEO_colorRange, SPA_POD_Id(SPA_VIDEO_COLOR_RANGE_0_255),
        0);
    return spa_pod_builder_pop(b, &whole);
}

// All of them, the best first. `chosen` is the layout the others and we agreed on.
static uint32_t offers(struct spa_pod_builder *b, const struct spa_pod **all, const uint64_t *chosen) {
    static const uint32_t formats[2] = {SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA};
    uint32_t count = 0;
    if (chosen) all[count++] = offer(b, share.agreed.format, chosen, 1);
    for (int i = 0; i < 2 && share.layout_count; i++) all[count++] = offer(b, formats[i], share.layouts, share.layout_count);
    for (int i = 0; i < 2; i++) all[count++] = offer(b, formats[i], NULL, 0);
    return count;
}
enum { MOST_OFFERS = 5, OFFER_ROOM = 8192 };

// --- Buffers --------------------------------------------------------------------------------

static bool lend_picture(Lent *l, struct spa_data *d) {
    Picture *p = calloc(1, sizeof *p);
    if (!p) return false;
    *p = (Picture){.format = FORMAT, .width = share.agreed.size.width, .height = share.agreed.size.height, .mips = 1};
    atomic_init(&p->held, 1);
    l->picture = p;
    const VkImageDrmFormatModifierListCreateInfoEXT layout = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT, .drmFormatModifierCount = 1, .pDrmFormatModifiers = &share.agreed.modifier};
    const VkExternalMemoryImageCreateInfo outside = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .pNext = &layout, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkImageCreateInfo wanted = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &outside, .imageType = VK_IMAGE_TYPE_2D, .format = FORMAT, .extent = {p->width, p->height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    if (vkCreateImage(gpu.device, &wanted, NULL, &p->image) != VK_SUCCESS) return false;
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(gpu.device, p->image, &needs);
    const VkMemoryDedicatedAllocateInfo alone = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = p->image};
    const VkExportMemoryAllocateInfo lent = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &alone, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkMemoryAllocateInfo room = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &lent, .allocationSize = needs.size, .memoryTypeIndex = memory_kind(needs.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    if (vkAllocateMemory(gpu.device, &room, NULL, &p->memory) != VK_SUCCESS || vkBindImageMemory(gpu.device, p->image, p->memory, 0) != VK_SUCCESS) return false;
    PFN_vkGetMemoryFdKHR give = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(gpu.device, "vkGetMemoryFdKHR");
    const VkMemoryGetFdInfoKHR which = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = p->memory, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    if (!give || give(gpu.device, &which, &l->fd) != VK_SUCCESS) return false;
    VkSubresourceLayout at;
    vkGetImageSubresourceLayout(gpu.device, p->image, &(VkImageSubresource){VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0}, &at);
    l->pitch = (uint32_t)at.rowPitch;
    l->offset = (uint32_t)at.offset;
    l->size = needs.size;
    d->type = SPA_DATA_DmaBuf;
    return true;
}

static bool lend_memory(Lent *l, struct spa_data *d) {
    l->pitch = share.agreed.size.width * 4;
    l->size = (size_t)l->pitch * share.agreed.size.height;
    l->fd = memfd_create("livebeat picture", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (l->fd < 0 || ftruncate(l->fd, (off_t)l->size) != 0) return false;
    fcntl(l->fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    l->shared = mmap(NULL, l->size, PROT_READ | PROT_WRITE, MAP_SHARED, l->fd, 0);
    if (l->shared == MAP_FAILED) l->shared = NULL;
    d->type = SPA_DATA_MemFd;
    d->data = l->shared;
    return l->shared && buffer_make(&l->copy, l->size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, FROM_CARD);
}

static void lent_free(Lent *l) {
    picture_drop(l->picture);
    buffer_free(&l->copy);
    if (l->shared) munmap(l->shared, l->size);
    if (l->fd >= 0) close(l->fd);
    free(l);
}

static void on_add_buffer(void *context, struct pw_buffer *b) {
    struct spa_data *d = &b->buffer->datas[0];
    Lent *l = calloc(1, sizeof *l);
    if (!l) return;
    l->fd = -1;
    const uint32_t kinds = d->type; // as bits
    if (share.on_card && kinds & 1u << SPA_DATA_DmaBuf ? !lend_picture(l, d) : !lend_memory(l, d)) {
        lent_free(l);
        pw_stream_set_error(share.end.stream, -ENOMEM, "no memory for a picture");
        return;
    }
    d->flags = SPA_DATA_FLAG_READWRITE;
    d->fd = l->fd;
    d->mapoffset = 0;
    d->maxsize = (uint32_t)l->size;
    d->chunk->offset = l->offset;
    d->chunk->size = l->pitch * share.agreed.size.height;
    d->chunk->stride = (int32_t)l->pitch;
    b->user_data = l;
}

static void on_remove_buffer(void *context, struct pw_buffer *b) {
    Lent *l = b->user_data;
    if (share.writing == b) share.writing = NULL;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < share.queued; i++) if (share.queue[i].buffer != b) share.queue[kept++] = share.queue[i];
    share.queued = kept;
    b->user_data = NULL;
    if (!l) return;
    // The card may still write into it. A frame that is written down gets there soon, as it needs nothing from here.
    if (l->ready) vkWaitSemaphores(gpu.device, &(VkSemaphoreWaitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &gpu.finished, .pValues = &l->ready}, 1000000000);
    lent_free(l);
}

// --- Agreement ------------------------------------------------------------------------------

static void on_param(void *context, uint32_t id, const struct spa_pod *param) {
    if (id != SPA_PARAM_Format) return;
    if (!param) {
        share.agreed = (struct spa_video_info_raw){0};
        return;
    }
    if (spa_format_video_raw_parse(param, &share.agreed) < 0) return;
    uint8_t room[OFFER_ROOM * 2];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod_prop *layout = spa_pod_find_prop(param, NULL, SPA_FORMAT_VIDEO_modifier);
    share.on_card = layout;
    if (layout && layout->flags & SPA_POD_PROP_FLAG_DONT_FIXATE) {
        // Several would do for both, and the first is as good as any.
        const struct spa_pod *all[MOST_OFFERS];
        uint32_t count, choice;
        const struct spa_pod *some = spa_pod_get_values(&layout->value, &count, &choice);
        const uint64_t chosen = count ? *(const uint64_t *)SPA_POD_BODY_CONST(some) : 0;
        pw_stream_update_params(share.end.stream, all, offers(&b, all, &chosen));
        return;
    }
    const uint32_t row = share.agreed.size.width * 4;
    const struct spa_pod *answers[2] = {
        spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(BUFFERS, 3, MOST_BUFFERS), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
            SPA_PARAM_BUFFERS_size, SPA_POD_Int((int32_t)(row * share.agreed.size.height)), SPA_PARAM_BUFFERS_stride, SPA_POD_Int((int32_t)row),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(share.on_card ? 1 << SPA_DATA_DmaBuf : 1 << SPA_DATA_MemFd)),
        spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
            SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_header))),
    };
    pw_stream_update_params(share.end.stream, answers, 2);
}

static void on_state(void *context, enum pw_stream_state before, enum pw_stream_state now, const char *problem) {
    share.streaming = now == PW_STREAM_STATE_STREAMING;
    atomic_store(&watched, share.streaming);
    if (now == PW_STREAM_STATE_PAUSED) pipe_hide(pw_stream_get_node_id(share.end.stream));
}

static const struct pw_stream_events stream_events = {PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_param, .add_buffer = on_add_buffer, .remove_buffer = on_remove_buffer};

static void connect_output(End *end) {
    share.streaming = false;
    struct pw_properties *about = pw_properties_new(
        PW_KEY_MEDIA_CLASS, "Video/Source", PW_KEY_MEDIA_ROLE, "Camera", // apps in a sandbox only get to see cameras
        PW_KEY_NODE_NAME, share.name, PW_KEY_NODE_DESCRIPTION, share.name, PW_KEY_APP_NAME, "Livebeat", PW_KEY_NODE_DRIVER, "true", NULL);
    if (!(end->stream = pw_stream_new(pipe_core(), share.name, about))) return;
    pw_stream_add_listener(end->stream, (struct spa_hook *)end->hook, &stream_events, NULL);
    uint8_t room[OFFER_ROOM];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod *all[MOST_OFFERS];
    pw_stream_connect(end->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS, all, offers(&b, all, NULL));
}

// --- Frames ---------------------------------------------------------------------------------

void share_format(uint32_t width, uint32_t height, uint32_t fps) {
    if (share.open) pipe_lock();
    const uint32_t w = width ? width : share.width, h = height ? height : share.height, rate = fps ? fps : share.fps;
    const bool changed = w != share.width || h != share.height || rate != share.fps;
    share.width = w;
    share.height = h;
    share.fps = rate;
    if (share.open && changed && share.end.stream) {
        uint8_t room[OFFER_ROOM];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
        const struct spa_pod *all[MOST_OFFERS];
        pw_stream_update_params(share.end.stream, all, offers(&b, all, NULL));
    }
    if (share.open) pipe_unlock();
}

void share_frame(VkCommandBuffer to, Picture *from, uint64_t frame) {
    if (!share.open || !atomic_load(&watched)) return;
    pipe_lock();
    struct pw_buffer *b = share.streaming && share.agreed.size.width == from->width && share.agreed.size.height == from->height ? pw_stream_dequeue_buffer(share.end.stream) : NULL;
    Lent *l = b ? b->user_data : NULL;
    if (l) {
        share.writing = b;
        l->ready = frame;
        image_barrier(to, from->image, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkImageSubresourceLayers all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkExtent3D size = {from->width, from->height, 1};
        if (l->picture) {
            image_barrier(to, l->picture->image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyImage(to, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l->picture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &(VkImageCopy){all, {0}, all, {0}, size});
            // Hands it to whoever reads it next, outside of Vulkan.
            const VkImageMemoryBarrier2 leave = {
                VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = gpu.family, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
                .image = l->picture->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            vkCmdPipelineBarrier2(to, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &leave});
        } else {
            vkCmdCopyImageToBuffer(to, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l->copy.buffer, 1, &(VkBufferImageCopy){.imageSubresource = all, .imageExtent = size});
        }
        image_barrier(to, from->image, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    pipe_unlock();
}

void share_submitted(void) {
    if (!share.open) return;
    pipe_lock();
    struct pw_buffer *b = share.writing;
    share.writing = NULL;
    if (b && share.queued < MOST_BUFFERS) {
        share.queue[share.queued].buffer = b;
        share.queue[share.queued++].ready = ((Lent *)b->user_data)->ready;
    }
    pipe_unlock();
    if (!b) return;
    pthread_mutex_lock(&share.lock);
    share.waiting = true;
    pthread_cond_signal(&share.more);
    pthread_mutex_unlock(&share.lock);
}

// Gives the oldest picture to the others.
static void hand_over(uint64_t ready) {
    pipe_lock();
    if (share.queued > 0 && share.queue[0].ready == ready) {
        struct pw_buffer *b = share.queue[0].buffer;
        Lent *l = b->user_data;
        memmove(share.queue, share.queue + 1, --share.queued * sizeof *share.queue);
        if (l->shared) memcpy(l->shared, l->copy.mapped, l->size);
        struct spa_meta_header *about = spa_buffer_find_meta_data(b->buffer, SPA_META_Header, sizeof *about);
        if (about) *about = (struct spa_meta_header){.pts = (int64_t)(seconds_now() * 1e9), .seq = share.count};
        share.count++;
        b->buffer->datas[0].chunk->size = l->pitch * share.agreed.size.height;
        b->buffer->datas[0].chunk->flags = 0;
        l->ready = 0;
        pw_stream_queue_buffer(share.end.stream, b); // and wakes the others, as we set the pace
    }
    pipe_unlock();
}

static void *run(void *context) {
    name_thread("livebeat share");
    for (;;) {
        pthread_mutex_lock(&share.lock);
        while (!share.waiting && !share.stop) pthread_cond_wait(&share.more, &share.lock);
        const bool stop = share.stop;
        share.waiting = false;
        pthread_mutex_unlock(&share.lock);
        if (stop) return NULL;
        for (;;) {
            pipe_lock();
            const uint64_t ready = share.queued ? share.queue[0].ready : 0;
            pipe_unlock();
            if (!ready) break;
            const VkSemaphoreWaitInfo frame = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &gpu.finished, .pValues = &ready};
            if (vkWaitSemaphores(gpu.device, &frame, 2000000000) == VK_ERROR_DEVICE_LOST) return NULL;
            hand_over(ready);
        }
    }
}

// --- Lifecycle ------------------------------------------------------------------------------

bool share_open(const char *name) {
    if (!pipe_open()) return false;
    snprintf(share.name, sizeof share.name, "%s", name);
    find_layouts();
    share.stop = share.waiting = false;
    if (pthread_create(&share.thread, NULL, run, NULL) != 0) {
        viz_fail("could not start sending through PipeWire");
        return false;
    }
    share.end.connect = connect_output;
    share.open = true;
    pipe_add(&share.end);
    return true;
}

void share_close(void) {
    if (!share.open) return;
    pthread_mutex_lock(&share.lock);
    share.stop = true;
    pthread_cond_signal(&share.more);
    pthread_mutex_unlock(&share.lock);
    pthread_join(share.thread, NULL);
    pipe_remove(&share.end);
    share.open = false;
    atomic_store(&watched, false);
    pipe_hide(PW_ID_ANY);
}

bool share_has_clients(void) { return atomic_load(&watched); }
