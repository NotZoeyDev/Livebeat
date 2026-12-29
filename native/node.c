#include "viz.h"

#include <stdbool.h>

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef SRWLOCK Lock;
#define LOCK_INIT SRWLOCK_INIT
#define lock_take AcquireSRWLockExclusive
#define lock_leave ReleaseSRWLockExclusive
#define symbol(library, name) GetProcAddress(library, name)
#define library_close FreeLibrary

static HMODULE library_open(const char *file) {
    wchar_t path[1024], whole[1024];
    // A whole path, or Windows would look for it in other folders as well.
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, file, -1, path, 1024)) return NULL;
    DWORD len = GetFullPathNameW(path, 1024, whole, NULL);
    if (len == 0 || len >= 1024) return NULL;
    return LoadLibraryExW(whole, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}
static const char *library_error(void) {
    static _Thread_local char text[256];
    DWORD code = GetLastError();
    DWORD len = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, text, sizeof text, NULL);
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) text[--len] = 0;
    if (len == 0) snprintf(text, sizeof text, "Windows error %lu", code);
    return text;
}
#else
#include <dlfcn.h>
#ifdef __linux__
#include <pthread.h>
typedef pthread_mutex_t Lock;
#define LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define lock_take pthread_mutex_lock
#define lock_leave pthread_mutex_unlock
#else
#include <os/lock.h>
typedef os_unfair_lock Lock;
#define LOCK_INIT OS_UNFAIR_LOCK_INIT
#define lock_take os_unfair_lock_lock
#define lock_leave os_unfair_lock_unlock
#endif
#define symbol(library, name) dlsym(library, name)
#define library_open(file) dlopen(file, RTLD_NOW | RTLD_LOCAL)
#define library_close dlclose
#define library_error dlerror
#endif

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

static Lock lock = LOCK_INIT;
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
    void *library = library_open(file);
    if (!library) {
        viz_fail("could not load the node: %s", library_error());
        return 0;
    }
    Node node = {0};
    *(void **)&node.describe = symbol(library, "node_describe");
    *(void **)&node.draw = symbol(library, "node_draw");
    *(void **)&node.numbers = symbol(library, "node_numbers");
    *(void **)&node.trap_code = symbol(library, "blood_last_trap_code");
    *(void **)&node.trap_message = symbol(library, "blood_last_trap_msg");
    if (!node.describe || !(node.draw || node.numbers) || !node.trap_code || !node.trap_message) {
        viz_fail("a node must export node_describe, and node_draw or node_numbers");
        library_close(library);
        return 0;
    }
    lock_take(&lock);
    uint64_t handle = 0;
    if (loaded < MAX_NODES) {
        nodes[loaded] = node;
        handle = ++loaded;
    }
    lock_leave(&lock);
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
    lock_take(&lock);
    snprintf(node->failure, sizeof node->failure, "%s", why && *why ? why : "the node hit a bug");
    node->failed = true;
    lock_leave(&lock);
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
    lock_take(&lock);
    size_t len = node->failed ? strlen(node->failure) : 0;
    memcpy(out, node->failure, len < cap ? len : cap);
    lock_leave(&lock);
    return len;
}
