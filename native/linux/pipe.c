// The one connection to PipeWire that sound, cameras, other apps' pictures and our own output share. It knows what
// there is to connect to, and when PipeWire restarts it connects everything of ours anew.
#include "linux.h"

#include <pipewire/pipewire.h>
#include <spa/utils/result.h>
#include <stdio.h>
#include <strings.h>

_Static_assert(sizeof(struct spa_hook) <= sizeof(((End *)0)->hook), "End needs room for a hook");

enum { TRY_AGAIN_SECONDS = 1 };

typedef struct Node {
    uint32_t id;
    int kind;
    char target[24]; // its serial number, which no other thing ever gets again
    char *name, *plain; // for people, and for PipeWire
    struct Node *next;
} Node;

static struct {
    struct pw_thread_loop *loop;
    struct pw_context *context;
    struct pw_core *core; // none while PipeWire is away
    struct pw_registry *registry;
    struct spa_hook core_hook, registry_hook;
    struct spa_source *again;
    int pending; // what `sync` waits for
    bool synced;
    Node *nodes;
    End *ends;
    uint32_t hidden;
} pipe_line = {.hidden = PW_ID_ANY};

void pipe_lock(void) { pw_thread_loop_lock(pipe_line.loop); }
void pipe_unlock(void) { pw_thread_loop_unlock(pipe_line.loop); }
struct pw_core *pipe_core(void) { return pipe_line.core; }

// --- What there is ------------------------------------------------------------------------

static void node_free(Node *n) {
    free(n->name);
    free(n->plain);
    free(n);
}

static void on_global(void *context, uint32_t id, uint32_t permissions, const char *type, uint32_t version, const struct spa_dict *about) {
    if (!about || strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;
    const char *class = spa_dict_lookup(about, PW_KEY_MEDIA_CLASS), *serial = spa_dict_lookup(about, PW_KEY_OBJECT_SERIAL);
    const char *plain = spa_dict_lookup(about, PW_KEY_NODE_NAME), *name = spa_dict_lookup(about, PW_KEY_NODE_DESCRIPTION);
    if (!class || !serial || !plain) return;
    int kind;
    if (strcmp(class, "Audio/Source") == 0 || strcmp(class, "Audio/Source/Virtual") == 0) kind = A_SOURCE;
    else if (strcmp(class, "Audio/Sink") == 0 || strcmp(class, "Audio/Duplex") == 0) kind = A_SINK;
    // A camera belongs to a device, what an app sends does not.
    else if (strcmp(class, "Video/Source") == 0) kind = spa_dict_lookup(about, PW_KEY_DEVICE_ID) ? A_CAMERA : AN_APP;
    else return;
    Node *n = calloc(1, sizeof *n), **end = &pipe_line.nodes;
    if (!n) return;
    n->id = id;
    n->kind = kind;
    snprintf(n->target, sizeof n->target, "%s", serial);
    n->name = strdup(name && *name ? name : plain);
    n->plain = strdup(plain);
    if (!n->name || !n->plain) return node_free(n);
    while (*end) end = &(*end)->next;
    *end = n;
}

static void on_global_remove(void *context, uint32_t id) {
    for (Node **at = &pipe_line.nodes; *at; at = &(*at)->next) {
        if ((*at)->id != id) continue;
        Node *gone = *at;
        *at = gone->next;
        return node_free(gone);
    }
}

static const struct pw_registry_events registry_events = {PW_VERSION_REGISTRY_EVENTS, .global = on_global, .global_remove = on_global_remove};

// What it is called in our lists; `after_sink` tells an output apart from an input of the same name.
static void shown_name(const Node *n, const char *after_sink, char *to, size_t cap) { snprintf(to, cap, "%s%s", n->name, n->kind == A_SINK ? after_sink : ""); }

static bool is_listed(const Node *n, uint32_t kinds) { return kinds >> n->kind & 1 && n->id != pipe_line.hidden; }

char *pipe_names(uint32_t kinds, const char *after_sink, const char *between) {
    char *made = NULL, name[512];
    size_t len = 0;
    FILE *to = open_memstream(&made, &len);
    if (!to) return NULL;
    if (pipe_line.loop) {
        pipe_lock();
        bool first = true;
        for (int kind = A_SOURCE; kind <= AN_APP; kind++) {
            for (const Node *n = pipe_line.nodes; n; n = n->next) {
                if (n->kind != kind || !is_listed(n, kinds)) continue;
                shown_name(n, after_sink, name, sizeof name);
                fprintf(to, "%s%s", first ? "" : between, name);
                first = false;
            }
        }
        pipe_unlock();
    }
    fclose(to);
    return made;
}

bool pipe_find(uint32_t kinds, const char *wanted, const char *after_sink, bool part, Found *found) {
    char name[512];
    const Node *best = NULL;
    if (!pipe_line.loop) return false;
    pipe_lock();
    for (int loose = 0; loose <= (part ? 1 : 0) && !best; loose++) {
        for (const Node *n = pipe_line.nodes; n && !best; n = n->next) {
            if (!is_listed(n, kinds)) continue;
            shown_name(n, after_sink, name, sizeof name);
            if (loose ? wanted[0] && strcasestr(name, wanted) : strcmp(name, wanted) == 0 || strcmp(n->plain, wanted) == 0) best = n;
        }
    }
    if (best) {
        memcpy(found->target, best->target, sizeof found->target);
        found->kind = best->kind;
    }
    pipe_unlock();
    return best;
}

void pipe_hide(uint32_t node) { pipe_line.hidden = node; }

// --- Connection ---------------------------------------------------------------------------

static void end_cut(End *end) {
    if (!end->stream) return;
    struct pw_stream *stream = end->stream;
    spa_hook_remove((struct spa_hook *)end->hook);
    memset(end->hook, 0, sizeof end->hook);
    pw_stream_destroy(stream);
    end->stream = NULL;
}

static void try_again_in(int seconds) {
    struct timespec when = {.tv_sec = seconds}, once = {0};
    pw_loop_update_timer(pw_thread_loop_get_loop(pipe_line.loop), pipe_line.again, &when, &once, false);
}

static void on_done(void *context, uint32_t id, int number) {
    if (id != PW_ID_CORE || number != pipe_line.pending) return;
    pipe_line.synced = true;
    pw_thread_loop_signal(pipe_line.loop, false);
}

static void on_error(void *context, uint32_t id, int number, int result, const char *message) {
    // Gone. Nothing of it can be taken down in here, so the timer does.
    if (id == PW_ID_CORE && result == -EPIPE) try_again_in(TRY_AGAIN_SECONDS);
}

static const struct pw_core_events core_events = {PW_VERSION_CORE_EVENTS, .done = on_done, .error = on_error};

static bool connect_core(void) {
    pipe_line.core = pw_context_connect(pipe_line.context, NULL, 0);
    if (!pipe_line.core) return false;
    pw_core_add_listener(pipe_line.core, &pipe_line.core_hook, &core_events, NULL);
    pipe_line.registry = pw_core_get_registry(pipe_line.core, PW_VERSION_REGISTRY, 0);
    if (pipe_line.registry) pw_registry_add_listener(pipe_line.registry, &pipe_line.registry_hook, &registry_events, NULL);
    pipe_line.synced = false;
    pipe_line.pending = pw_core_sync(pipe_line.core, PW_ID_CORE, 0);
    return true;
}

static void on_again(void *context, uint64_t times) {
    if (pipe_line.core) {
        for (End *end = pipe_line.ends; end; end = end->next) end_cut(end);
        if (pipe_line.registry) {
            spa_hook_remove(&pipe_line.registry_hook);
            pw_proxy_destroy((struct pw_proxy *)pipe_line.registry);
        }
        spa_hook_remove(&pipe_line.core_hook);
        pw_core_disconnect(pipe_line.core);
        pipe_line.registry = NULL;
        pipe_line.core = NULL;
        while (pipe_line.nodes) on_global_remove(NULL, pipe_line.nodes->id);
    }
    if (!connect_core()) return try_again_in(TRY_AGAIN_SECONDS);
    for (End *end = pipe_line.ends; end; end = end->next) end->connect(end);
}

bool pipe_open(void) {
    static pthread_mutex_t opening = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&opening);
    bool ok = pipe_line.loop;
    if (!ok) {
        pw_init(NULL, NULL);
        struct pw_thread_loop *loop = pw_thread_loop_new("livebeat pipe", NULL);
        pipe_line.context = loop ? pw_context_new(pw_thread_loop_get_loop(loop), NULL, 0) : NULL;
        if (pipe_line.context) {
            pipe_line.loop = loop;
            pipe_line.again = pw_loop_add_timer(pw_thread_loop_get_loop(loop), on_again, NULL);
            ok = connect_core() && pw_thread_loop_start(loop) == 0;
        }
        if (ok) {
            // Until it has told all there is, the lists would be empty.
            pipe_lock();
            for (int i = 0; i < 3 && !pipe_line.synced; i++) pw_thread_loop_timed_wait(loop, 1);
            pipe_unlock();
        } else {
            if (pipe_line.context) pw_context_destroy(pipe_line.context);
            if (loop) pw_thread_loop_destroy(loop);
            memset(&pipe_line, 0, sizeof pipe_line);
            pipe_line.hidden = PW_ID_ANY;
            viz_fail("PipeWire does not answer; is it running?");
        }
    }
    pthread_mutex_unlock(&opening);
    return ok;
}

void pipe_add(End *end) {
    pipe_lock();
    end->next = pipe_line.ends;
    pipe_line.ends = end;
    if (pipe_line.core) end->connect(end);
    pipe_unlock();
}

void pipe_remove(End *end) {
    if (!pipe_line.loop) return;
    pipe_lock();
    for (End **at = &pipe_line.ends; *at; at = &(*at)->next) {
        if (*at != end) continue;
        *at = end->next;
        break;
    }
    end_cut(end);
    pipe_unlock();
}
