// The output in a window of its own, or full screen on a projector, and the system's file windows and questions, all
// through SDL, which wants to be used from one thread. Another one draws, so nothing that happens here can hold up the
// picture, and neither can hold up the show. The twin of ../mac/screen.m and of parts of ../win/app.c.
#include "linux.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <dbus/dbus.h>
#include <fontconfig/fontconfig.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

enum { LEAST_WIDTH = 320, CURSOR_HIDES_AFTER = 2000, PAINTINGS = 2, MOST_IMAGES = 8, MOST_TYPED = 16 };

// --- Drawing ------------------------------------------------------------------------------

typedef struct {
    SDL_Window *window;
    VkSurfaceKHR surface;
    pthread_t thread;
    bool drawing; // the thread runs
    atomic_bool closing;
    atomic_uint size; // of what is inside the window, width above height
    bool full;
    uint64_t moved; // when the pointer last did
} Output;

typedef struct {
    VkSwapchainKHR chain;
    VkFormat format;
    VkPresentModeKHR mode;
    VkPipeline pipeline;
    VkFormat pipeline_format;
    uint32_t width, height, count;
    VkImage images[MOST_IMAGES];
    VkImageView views[MOST_IMAGES];
    VkSemaphore drawn[MOST_IMAGES];
    struct { VkCommandPool pool; VkCommandBuffer commands; VkFence done; VkSemaphore free; Picture *shown; } paintings[PAINTINGS];
    uint32_t next;
} Easel;

static void card_rest(void) {
    pthread_mutex_lock(&gpu.queue_lock);
    vkQueueWaitIdle(gpu.queue);
    pthread_mutex_unlock(&gpu.queue_lock);
}

static void free_images(Easel *e) {
    for (uint32_t i = 0; i < e->count; i++) {
        if (e->views[i]) vkDestroyImageView(gpu.device, e->views[i], NULL);
        if (e->drawn[i]) vkDestroySemaphore(gpu.device, e->drawn[i], NULL);
        e->views[i] = VK_NULL_HANDLE;
        e->drawn[i] = VK_NULL_HANDLE;
    }
    e->count = 0;
}

static bool open_easel(Easel *e, VkSurfaceKHR surface) {
    VkBool32 can = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(gpu.card, gpu.family, surface, &can);
    VkSurfaceFormatKHR formats[64];
    uint32_t count = COUNT(formats);
    if (!can || vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.card, surface, &count, formats) < 0) return false;
    // Our pictures are sRGB already, so nothing may turn them into that once more.
    for (uint32_t i = 0; i < count && !e->format; i++) if ((formats[i].format == VK_FORMAT_B8G8R8A8_UNORM || formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) e->format = formats[i].format;
    VkPresentModeKHR modes[16];
    count = COUNT(modes);
    e->mode = VK_PRESENT_MODE_FIFO_KHR;
    // The newest picture at each refresh, rather than a queue of older ones.
    if (vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.card, surface, &count, modes) >= 0) for (uint32_t i = 0; i < count; i++) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) e->mode = modes[i];
    bool ok = e->format && (e->pipeline = show_pipeline(e->format));
    for (int i = 0; i < PAINTINGS; i++) {
        ok = ok && vkCreateCommandPool(gpu.device, &(VkCommandPoolCreateInfo){VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = gpu.family}, NULL, &e->paintings[i].pool) == VK_SUCCESS;
        ok = ok && vkAllocateCommandBuffers(gpu.device, &(VkCommandBufferAllocateInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = e->paintings[i].pool, .commandBufferCount = 1}, &e->paintings[i].commands) == VK_SUCCESS;
        ok = ok && vkCreateFence(gpu.device, &(VkFenceCreateInfo){VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT}, NULL, &e->paintings[i].done) == VK_SUCCESS;
        ok = ok && vkCreateSemaphore(gpu.device, &(VkSemaphoreCreateInfo){VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}, NULL, &e->paintings[i].free) == VK_SUCCESS;
    }
    return ok;
}

static void close_easel(Easel *e) {
    card_rest();
    free_images(e);
    if (e->chain) vkDestroySwapchainKHR(gpu.device, e->chain, NULL);
    for (int i = 0; i < PAINTINGS; i++) {
        picture_swap(&e->paintings[i].shown, NULL);
        if (e->paintings[i].free) vkDestroySemaphore(gpu.device, e->paintings[i].free, NULL);
        if (e->paintings[i].done) vkDestroyFence(gpu.device, e->paintings[i].done, NULL);
        if (e->paintings[i].pool) vkDestroyCommandPool(gpu.device, e->paintings[i].pool, NULL);
    }
    if (e->pipeline) vkDestroyPipeline(gpu.device, e->pipeline, NULL);
}

// Makes the chain anew for this size, or because the window changed in another way.
static bool fit(Easel *e, VkSurfaceKHR surface, uint32_t width, uint32_t height) {
    VkSurfaceCapabilitiesKHR can;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.card, surface, &can) != VK_SUCCESS) return false;
    VkExtent2D size = can.currentExtent.width != UINT32_MAX ? can.currentExtent : (VkExtent2D){width, height};
    size.width = MIN(MAX(size.width, can.minImageExtent.width), can.maxImageExtent.width);
    size.height = MIN(MAX(size.height, can.minImageExtent.height), can.maxImageExtent.height);
    if (!size.width || !size.height) return false;
    if (e->chain) card_rest();
    free_images(e);
    const VkSwapchainKHR before = e->chain;
    const uint32_t most = can.maxImageCount ? MIN(can.maxImageCount, MOST_IMAGES) : MOST_IMAGES;
    const VkSwapchainCreateInfoKHR wanted = {
        VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface, .minImageCount = MIN(MAX(can.minImageCount + 1, 3), most), .imageFormat = e->format,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, .imageExtent = size, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .preTransform = can.currentTransform, .compositeAlpha = can.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        .presentMode = e->mode, .clipped = VK_TRUE, .oldSwapchain = before,
    };
    e->chain = VK_NULL_HANDLE;
    bool ok = vkCreateSwapchainKHR(gpu.device, &wanted, NULL, &e->chain) == VK_SUCCESS;
    if (before) vkDestroySwapchainKHR(gpu.device, before, NULL);
    e->count = MOST_IMAGES;
    ok = ok && vkGetSwapchainImagesKHR(gpu.device, e->chain, &e->count, e->images) == VK_SUCCESS;
    if (!ok) e->count = 0;
    for (uint32_t i = 0; i < e->count; i++) {
        const VkImageViewCreateInfo view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = e->images[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = e->format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        ok = ok && vkCreateImageView(gpu.device, &view, NULL, &e->views[i]) == VK_SUCCESS
          && vkCreateSemaphore(gpu.device, &(VkSemaphoreCreateInfo){VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}, NULL, &e->drawn[i]) == VK_SUCCESS;
    }
    e->width = size.width;
    e->height = size.height;
    return ok;
}

// Shows `frame`, held by the caller until here, or black without one. False when the chain no longer fits.
static bool paint(Easel *e, Picture *frame) {
    const uint32_t now = e->next;
    if (vkWaitForFences(gpu.device, 1, &e->paintings[now].done, VK_TRUE, 1000000000) != VK_SUCCESS) {
        picture_drop(frame);
        return true;
    }
    picture_swap(&e->paintings[now].shown, frame);
    uint32_t at = 0;
    const VkResult got = vkAcquireNextImageKHR(gpu.device, e->chain, 100000000, e->paintings[now].free, VK_NULL_HANDLE, &at);
    if (got == VK_TIMEOUT || got == VK_NOT_READY) return true; // nobody sees the window now
    if (got != VK_SUCCESS && got != VK_SUBOPTIMAL_KHR) return false;
    const VkCommandBuffer to = e->paintings[now].commands;
    vkResetCommandPool(gpu.device, e->paintings[now].pool, 0);
    vkBeginCommandBuffer(to, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT});
    image_barrier(to, e->images[at], 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkRenderingAttachmentInfo color = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = e->views[at], .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = {0, 0, 0, 1},
    };
    vkCmdBeginRendering(to, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {e->width, e->height}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color});
    if (frame) {
        // The whole picture, with black beside it where the screen has another shape.
        const double w = e->width, h = e->height, scale = MIN(w / frame->width, h / frame->height);
        const double shown_w = round(frame->width * scale), shown_h = round(frame->height * scale), x = floor((w - shown_w) / 2), y = floor((h - shown_h) / 2);
        vkCmdSetViewport(to, 0, 1, &(VkViewport){(float)x, (float)(y + shown_h), (float)shown_w, (float)-shown_h, 0, 1}); // see `set_viewport`
        vkCmdSetScissor(to, 0, 1, &(VkRect2D){.extent = {e->width, e->height}});
        show_picture(to, e->pipeline, frame);
    }
    vkCmdEndRendering(to);
    image_barrier(to, e->images[at], 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkEndCommandBuffer(to);
    const VkSemaphoreSubmitInfo before = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = e->paintings[now].free, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    const VkSemaphoreSubmitInfo after = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = e->drawn[at], .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    const VkCommandBufferSubmitInfo commands = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = to};
    const VkSubmitInfo2 all = {
        VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &before, .commandBufferInfoCount = 1, .pCommandBufferInfos = &commands,
        .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &after,
    };
    const VkPresentInfoKHR show = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &e->drawn[at], .swapchainCount = 1, .pSwapchains = &e->chain, .pImageIndices = &at};
    vkResetFences(gpu.device, 1, &e->paintings[now].done);
    pthread_mutex_lock(&gpu.queue_lock);
    VkResult result = vkQueueSubmit2(gpu.queue, 1, &all, e->paintings[now].done);
    if (result == VK_SUCCESS) result = vkQueuePresentKHR(gpu.queue, &show);
    pthread_mutex_unlock(&gpu.queue_lock);
    e->next = (now + 1) % PAINTINGS;
    return result == VK_SUCCESS && got == VK_SUCCESS;
}

static void rest(int milliseconds) { nanosleep(&(struct timespec){milliseconds / 1000, milliseconds % 1000 * 1000000l}, NULL); }

static void *draw(void *context) {
    Output *o = context;
    name_thread("livebeat window");
    Easel e = {0};
    const bool ok = open_easel(&e, o->surface);
    uint32_t fitted = 0;
    uint64_t last = UINT64_MAX;
    while (ok && !atomic_load(&o->closing)) {
        const uint32_t size = atomic_load(&o->size);
        const bool anew = size != fitted;
        if (anew) {
            if (!size || !fit(&e, o->surface, size >> 16, size & 0xFFFF)) {
                rest(50);
                continue;
            }
            fitted = size;
        }
        uint64_t serial = 0;
        Picture *frame = screen_frame(&serial);
        if (serial == last && !anew) { // seen already
            picture_drop(frame);
            rest(1);
            continue;
        }
        last = serial;
        if (!paint(&e, frame)) fitted = 0;
    }
    close_easel(&e);
    return NULL;
}

// --- SDL's thread ---------------------------------------------------------------------------

typedef enum { NOTHING, OPEN_OUTPUT, CLOSE_OUTPUT, ASK_FILE, ASK } Errand;
typedef struct {
    Errand what;
    // ASK_FILE
    uint32_t kind;
    const char *title, *folder;
    char *path; // malloc'd
    // ASK
    const char *question, *more, *yes, *no;
    int answer;
    bool done;
} Order;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // guards what follows
static pthread_cond_t ordered = PTHREAD_COND_INITIALIZER, finished = PTHREAD_COND_INITIALIZER;
static Order *order; // the main thread waits for it, so there is only ever one
static uint32_t typed[MOST_TYPED];
static uint32_t typed_count;
static atomic_bool is_open;
static atomic_bool asking; // a file window is open

static void finish(Order *o) {
    pthread_mutex_lock(&lock);
    o->done = true;
    pthread_cond_signal(&finished);
    pthread_mutex_unlock(&lock);
}

static void SDLCALL on_file(void *context, const char *const *files, int filter) {
    Order *o = context;
    if (files && files[0]) o->path = strdup(files[0]);
    atomic_store(&asking, false);
    finish(o); // and with it the order goes
}

static void ask_file(Order *o) {
    static const SDL_DialogFileFilter filters[] = {
        [VIZ_OPEN_PROJECT] = {"Projects", "json"}, [VIZ_SAVE_PROJECT] = {"Projects", "json"},
        [VIZ_PICK_IMAGE] = {"Images", "png;jpg;jpeg;jfif;gif;bmp;tif;tiff;webp;avif;ico;dds;tga;qoi"},
        [VIZ_PICK_VIDEO] = {"Videos", "mp4;m4v;mov;mkv;webm;avi;wmv;mpg;mpeg;ts;m2ts;3gp;ogv;gif"},
        [VIZ_PICK_FOLDER] = {0},
        [VIZ_PICK_SHADER] = {"All files", "*"}, // people save them under any extension
        [VIZ_PICK_MODEL] = {"3D models", "fbx;gltf;glb;obj;stl;ply"},
        [VIZ_PICK_FONT] = {"Fonts", "ttf;otf;ttc"},
        [VIZ_PICK_MOVES] = {"Movements", "anim;fbx;glb;gltf"},
        [VIZ_PICK_SOUND] = {"Audio files", "mp3;m4a;aac;wav;flac;ogg;oga;opus;aif;aiff;wma;mka"},
    };
    const SDL_PropertiesID about = SDL_CreateProperties();
    SDL_SetStringProperty(about, SDL_PROP_FILE_DIALOG_TITLE_STRING, o->title);
    if (o->folder) SDL_SetStringProperty(about, SDL_PROP_FILE_DIALOG_LOCATION_STRING, o->folder);
    if (filters[o->kind].name) {
        SDL_SetPointerProperty(about, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, (void *)&filters[o->kind]);
        SDL_SetNumberProperty(about, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
    }
    SDL_ShowFileDialogWithProperties(o->kind == VIZ_SAVE_PROJECT ? SDL_FILEDIALOG_SAVEFILE : o->kind == VIZ_PICK_FOLDER ? SDL_FILEDIALOG_OPENFOLDER : SDL_FILEDIALOG_OPENFILE, on_file, o, about);
    SDL_DestroyProperties(about);
}

static void ask(Order *o) {
    enum { CANCEL, YES, NO };
    // SDL lists them from the right.
    SDL_MessageBoxButtonData buttons[3] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, YES, o->yes}, {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, CANCEL, "Cancel"}};
    int count = 2;
    if (o->no) buttons[count++] = (SDL_MessageBoxButtonData){0, NO, o->no};
    char *text = NULL;
    if (asprintf(&text, "%s\n\n%s", o->question, o->more) < 0) text = NULL;
    const SDL_MessageBoxData box = {.flags = SDL_MESSAGEBOX_INFORMATION, .title = "Livebeat", .message = text ? text : o->question, .numbuttons = count, .buttons = buttons};
    int answer = CANCEL;
    // Without an answer the app could never close.
    if (!SDL_ShowMessageBox(&box, &answer)) answer = o->no ? NO : CANCEL;
    o->answer = answer == YES ? 1 : answer == NO ? 2 : 0;
    free(text);
    finish(o);
}

static void note_size(Output *o) {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(o->window, &w, &h);
    atomic_store(&o->size, w > 0 && h > 0 ? (uint32_t)MIN(w, 0xFFFF) << 16 | (uint32_t)MIN(h, 0xFFFF) : 0);
}

static bool open_output(Output *o) {
    *o = (Output){0};
    o->window = SDL_CreateWindow("Livebeat output", 960, 540, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_ALWAYS_ON_TOP);
    if (!o->window) return false;
    SDL_SetWindowMinimumSize(o->window, LEAST_WIDTH, LEAST_WIDTH * 9 / 16);
    SDL_SetWindowAspectRatio(o->window, 16.0f / 9.0f, 16.0f / 9.0f);
    if (SDL_Vulkan_CreateSurface(o->window, gpu.instance, NULL, &o->surface)) {
        SDL_DisableScreenSaver(); // keeps the projector on
        note_size(o);
        o->moved = SDL_GetTicks();
        o->drawing = pthread_create(&o->thread, NULL, draw, o) == 0;
    }
    return o->drawing;
}

static void close_output(Output *o) {
    if (o->drawing) {
        atomic_store(&o->closing, true);
        pthread_join(o->thread, NULL);
    }
    if (o->surface) SDL_Vulkan_DestroySurface(gpu.instance, o->surface, NULL);
    if (o->window) SDL_DestroyWindow(o->window);
    if (o->drawing) screen_stop_copies();
    *o = (Output){0};
    SDL_ShowCursor();
    SDL_EnableScreenSaver();
    atomic_store(&is_open, false);
}

static void toggle_full(Output *o) {
    o->full = !o->full;
    // The picture's own shape would keep it from filling another one.
    SDL_SetWindowAspectRatio(o->window, o->full ? 0.0f : 16.0f / 9.0f, o->full ? 0.0f : 16.0f / 9.0f);
    SDL_SetWindowFullscreen(o->window, o->full);
    o->moved = SDL_GetTicks();
    if (!o->full) SDL_ShowCursor();
}

// Shortcuts mean the app's own window, so scenes change by key from here too.
static void pass_on(const SDL_KeyboardEvent *key) {
    const uint32_t code = key->key == SDLK_RETURN || key->key == SDLK_KP_ENTER ? 13 : key->key;
    if (code > 126 || key->repeat) return;
    const uint32_t mods = 1u | (key->mod & SDL_KMOD_SHIFT ? 2u : 0u);
    pthread_mutex_lock(&lock);
    if (typed_count < MOST_TYPED) typed[typed_count++] = VIZ_MENU_KEY | mods << 16 | code;
    pthread_mutex_unlock(&lock);
}

static void hear(Output *o, const SDL_Event *e) {
    if (!o->window) return;
    switch (e->type) {
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: case SDL_EVENT_WINDOW_RESIZED: case SDL_EVENT_WINDOW_RESTORED: note_size(o); break;
        case SDL_EVENT_WINDOW_MINIMIZED: atomic_store(&o->size, 0); break;
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: if (o->full) toggle_full(o); break; // by the desktop's own doing
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: close_output(o); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: if (e->button.button == SDL_BUTTON_LEFT && e->button.clicks == 2) toggle_full(o); break;
        case SDL_EVENT_MOUSE_MOTION:
            o->moved = SDL_GetTicks();
            if (!SDL_CursorVisible()) SDL_ShowCursor();
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e->key.key == SDLK_ESCAPE && o->full) toggle_full(o);
            else if (e->key.key == SDLK_F11 && !e->key.repeat) toggle_full(o);
            else if (e->key.mod & SDL_KMOD_CTRL) pass_on(&e->key);
            break;
        default: break;
    }
}

static void *run(void *context) {
    name_thread("livebeat sdl");
    static Output output; // only this thread's, but the drawing one reads it
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
    SDL_SetAppMetadata("Livebeat", NULL, "livebeat"); // as `ui` names the app's window, so both wear one icon
    const bool ok = SDL_Init(SDL_INIT_VIDEO);
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!order && !output.window && !atomic_load(&asking)) pthread_cond_wait(&ordered, &lock);
        Order *o = order;
        order = NULL;
        pthread_mutex_unlock(&lock);
        if (o) switch (o->what) {
            case OPEN_OUTPUT:
                if (ok && !output.window) {
                    if (open_output(&output)) atomic_store(&is_open, true);
                    else close_output(&output);
                }
                finish(o);
                break;
            case CLOSE_OUTPUT:
                if (output.window) close_output(&output);
                finish(o);
                break;
            case ASK_FILE:
                atomic_store(&asking, true);
                ask_file(o);
                break;
            case ASK: ask(o); break;
            default: finish(o); break;
        }
        if (!ok) continue;
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 10)) do hear(&output, &e); while (SDL_PollEvent(&e));
        if (output.full && SDL_CursorVisible() && SDL_GetTicks() - output.moved > CURSOR_HIDES_AFTER) SDL_HideCursor();
    }
}

// Has SDL's thread do it and waits. False when there is no such thread.
static bool have_done(Order *o) {
    static bool started; // main thread only
    pthread_t thread;
    if (!started) {
        started = pthread_create(&thread, NULL, run, NULL) == 0;
        if (!started) return false;
        pthread_detach(thread);
    }
    pthread_mutex_lock(&lock);
    order = o;
    pthread_cond_signal(&ordered);
    while (!o->done) pthread_cond_wait(&finished, &lock);
    pthread_mutex_unlock(&lock);
    return true;
}

// --- For the app ----------------------------------------------------------------------------

uint32_t viz_screen_is_open(void) { return atomic_load(&is_open); }

void viz_screen_show(uint32_t open) {
    if (!open == !viz_screen_is_open() || (open && !gpu.device)) return;
    have_done(&(Order){.what = open ? OPEN_OUTPUT : CLOSE_OUTPUT});
}

uint64_t viz_ask_file(uint32_t what, const uint8_t *title, size_t title_len, const uint8_t *folder, size_t folder_len, uint8_t *out, size_t cap) {
    if (what > VIZ_PICK_SOUND) return 0;
    char *words = text_of(title, title_len), *start = folder_len ? whole_path(folder, folder_len) : NULL;
    // A name after the folder is what a new file is called at first.
    char *with_name = NULL;
    if (start && asprintf(&with_name, "%s/%s", start, what == VIZ_SAVE_PROJECT ? "Untitled.json" : "") < 0) with_name = NULL;
    Order o = {.what = ASK_FILE, .kind = what, .title = words ? words : "", .folder = with_name};
    have_done(&o);
    size_t len = 0;
    if (o.path) {
        char *path = o.path;
        const char *dot = strrchr(file_name(path), '.');
        if (what == VIZ_SAVE_PROJECT && (!dot || strcasecmp(dot, ".json") != 0) && asprintf(&path, "%s.json", o.path) < 0) path = o.path;
        len = strlen(path);
        if (len <= cap) memcpy(out, path, len);
        else len = 0;
        if (path != o.path) free(path);
        free(o.path);
    }
    free(with_name);
    free(start);
    free(words);
    return len;
}

uint64_t viz_ask(const uint8_t *question, size_t question_len, const uint8_t *more, size_t more_len, const uint8_t *yes, size_t yes_len, const uint8_t *no, size_t no_len) {
    char *texts[4] = {text_of(question, question_len), text_of(more, more_len), text_of(yes, yes_len), no_len ? text_of(no, no_len) : NULL};
    Order o = {.what = ASK, .question = texts[0], .more = texts[1], .yes = texts[2], .no = texts[3]};
    const bool ok = texts[0] && texts[1] && texts[2] && have_done(&o);
    for (int i = 0; i < 4; i++) free(texts[i]);
    return ok ? (uint64_t)o.answer : no_len ? 2 : 0;
}

uint64_t viz_menu_take(void) {
    pthread_mutex_lock(&lock);
    const uint32_t one = typed_count ? typed[0] : 0;
    if (typed_count) memmove(typed, typed + 1, --typed_count * sizeof *typed);
    pthread_mutex_unlock(&lock);
    return one;
}

// Once the app has its window: keeps the computer from going to sleep in the middle of a show, for as long as this runs.
void viz_wear_icon(void) {
    DBusConnection *bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, NULL);
    if (!bus) return;
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    DBusMessage *call = dbus_message_new_method_call("org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit"), *reply = NULL;
    const char *what = "sleep:idle", *who = "Livebeat", *why = "A show is running", *how = "block";
    if (call && dbus_message_append_args(call, DBUS_TYPE_STRING, &what, DBUS_TYPE_STRING, &who, DBUS_TYPE_STRING, &why, DBUS_TYPE_STRING, &how, DBUS_TYPE_INVALID)) reply = dbus_connection_send_with_reply_and_block(bus, call, 1000, NULL);
    int held = -1; // open until the program ends
    if (reply) dbus_message_get_args(reply, NULL, DBUS_TYPE_UNIX_FD, &held, DBUS_TYPE_INVALID);
    if (reply) dbus_message_unref(reply);
    if (call) dbus_message_unref(call);
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
}

// Before anything looks for fonts: `ui` takes the arrows of its lists from DejaVu Sans, which not every system has. The
// AppImage brings it, for this program alone.
__attribute__((constructor)) static void add_font(void) {
    char path[4096 + 64];
    const ssize_t len = readlink("/proc/self/exe", path, 4096);
    char *end = len > 0 && len < 4096 ? memrchr(path, '/', (size_t)len) : NULL;
    if (!end) return;
    strcpy(end, "/../share/livebeat/fonts/DejaVuSans.ttf");
    if (access(path, R_OK) == 0) FcConfigAppFontAddFile(NULL, (const FcChar8 *)path);
}

void viz_pump(uint32_t milliseconds) { rest((int)milliseconds); }

// What only the others need: here the app draws its menus itself, and uses the clipboard and pointers of `ui`.
void viz_mind_title_bar(void) {}
void viz_show_pointer(uint32_t which) {}
void viz_menu_make(void) {}
void viz_menu_state(uint64_t off, uint64_t on) {}
void viz_menu_recent(const uint8_t *paths, size_t len) {}
void viz_menu_examples(const uint8_t *names, size_t len) {}
uint64_t viz_take_pinch(float *out, size_t cap) { return 0; }
void viz_show_link(const uint8_t *link, size_t len) {
    char asked[1024], url[PATH_MAX + 8];
    snprintf(asked, sizeof asked, "%.*s", (int)len, (const char *)link);
    if (strncmp(asked, "https://", 8) == 0) { SDL_OpenURL(asked); return; }
    char *whole = realpath(asked, NULL);
    if (!whole) return;
    snprintf(url, sizeof url, "file://%s", whole);
    free(whole);
    SDL_OpenURL(url);
}

void viz_clipboard_write(const uint8_t *text, size_t len) {}
uint64_t viz_clipboard_read(uint8_t *out, size_t cap) { return 0; }
