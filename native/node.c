#include "viz.h"

#include <stdbool.h>

#include <dlfcn.h>
#include <os/lock.h>
#include <stdio.h>
#include <string.h>

// Libraries are never unloaded: their thread state cannot be torn down while the render thread
// lives, and an idle one costs about 100 KB.
enum { MAX_NODES = 1024 };

typedef struct {
    uint64_t (*describe)(uint8_t *, size_t);
    uint64_t (*draw)(const VizMusic *, const float *, size_t, const VizShape *, size_t, VizShape *, size_t);
    uint64_t (*numbers)(const VizMusic *, const float *, size_t, float *, size_t);
    int32_t (*trap_code)(void);
    const char *(*trap_message)(void);
    bool failed;
    char failure[512];
} Node;

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static Node nodes[MAX_NODES];
static uint64_t loaded;

uint64_t viz_node_load(const uint8_t *path, size_t path_len) {
    char file[1024];
    if (path_len >= sizeof file) {
        viz_fail("the path is too long");
        return 0;
    }
    memcpy(file, path, path_len);
    file[path_len] = 0;
    void *library = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        viz_fail("could not load the node: %s", dlerror());
        return 0;
    }
    Node node = {0};
    *(void **)&node.describe = dlsym(library, "node_describe");
    *(void **)&node.draw = dlsym(library, "node_draw");
    *(void **)&node.numbers = dlsym(library, "node_numbers");
    *(void **)&node.trap_code = dlsym(library, "blood_last_trap_code");
    *(void **)&node.trap_message = dlsym(library, "blood_last_trap_msg");
    if (!node.describe || !(node.draw || node.numbers) || !node.trap_code || !node.trap_message) {
        viz_fail("a node must export node_describe, and node_draw or node_numbers");
        dlclose(library);
        return 0;
    }
    os_unfair_lock_lock(&lock);
    uint64_t handle = 0;
    if (loaded < MAX_NODES) {
        nodes[loaded] = node;
        handle = ++loaded;
    }
    os_unfair_lock_unlock(&lock);
    if (!handle) viz_fail("too many node versions this session; restart the app");
    return handle;
}

// Entries never move and only `failed` changes once a handle is given out.
static Node *find(uint64_t handle) { return handle >= 1 && handle <= MAX_NODES ? &nodes[handle - 1] : NULL; }

// A bug in Blood code stops at the library's edge: it returns 0 and leaves a trap code. The node
// is then left out until it is rebuilt.
static uint64_t checked(Node *node, uint64_t count, uint64_t cap) {
    int32_t code = node->trap_code();
    if (code == 0) return count < cap ? count : cap;
    const char *why = node->trap_message();
    os_unfair_lock_lock(&lock);
    snprintf(node->failure, sizeof node->failure, "%s", why && *why ? why : "the node hit a bug");
    node->failed = true;
    os_unfair_lock_unlock(&lock);
    return 0;
}

uint64_t viz_node_describe(uint64_t handle, uint8_t *out, size_t cap) {
    Node *node = find(handle);
    return node && node->describe ? checked(node, node->describe(out, cap), cap) : 0;
}

uint64_t viz_node_draw(uint64_t handle, const VizMusic *music, const float *values, size_t value_count, VizShape *arena,
                       size_t arena_len, uint64_t source, uint64_t source_count, uint64_t out) {
    Node *node = find(handle);
    if (!node || !node->draw || node->failed || out > arena_len || source + source_count > out) return 0;
    uint64_t cap = arena_len - out;
    return checked(node, node->draw(music, values, value_count, arena + source, source_count, arena + out, cap), cap);
}

uint64_t viz_node_numbers(uint64_t handle, const VizMusic *music, const float *values, size_t value_count, float *out, size_t cap) {
    Node *node = find(handle);
    if (!node || !node->numbers || node->failed) return 0;
    return checked(node, node->numbers(music, values, value_count, out, cap), cap);
}

uint64_t viz_node_failed(uint64_t handle, uint8_t *out, size_t cap) {
    Node *node = find(handle);
    if (!node) return 0;
    os_unfair_lock_lock(&lock);
    size_t len = node->failed ? strlen(node->failure) : 0;
    memcpy(out, node->failure, len < cap ? len : cap);
    os_unfair_lock_unlock(&lock);
    return len;
}
