// The door between the open app and `livebeat mcp`: one line of JSON in, one line back, over a socket
// that only this user can open. Also what a program needs to know to find and run itself. The twin of ../mac/agent.m.
#include "linux.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum { LONGEST_LINE = 4 << 20, ANSWER_SECONDS = 90 };
typedef struct { uint8_t *data; size_t len; } Text;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // guards the question and its answer
static pthread_cond_t answered = PTHREAD_COND_INITIALIZER;
static Text question, answer;
static bool asked, taken, stopping; // a question waits, and the window has it
static int listener = -1, stop = -1;
static pthread_t server;
static struct sockaddr_un place;

static bool find_place(void) {
    const char *given = getenv("LIVEBEAT_SOCKET"), *run = getenv("XDG_RUNTIME_DIR");
    place.sun_family = AF_UNIX;
    const int len = given ? snprintf(place.sun_path, sizeof place.sun_path, "%s", given)
                  : run && run[0] == '/' ? snprintf(place.sun_path, sizeof place.sun_path, "%s/livebeat.sock", run)
                                         : snprintf(place.sun_path, sizeof place.sun_path, "/tmp/livebeat-%u.sock", (unsigned)getuid());
    return len > 0 && (size_t)len < sizeof place.sun_path;
}

static bool send_all(int fd, const uint8_t *at, size_t left) {
    while (left > 0) {
        const ssize_t n = send(fd, at, left, MSG_NOSIGNAL);
        if (n <= 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n;
        left -= (size_t)n;
    }
    return true;
}

// Reads up to the first newline, nothing when that does not come.
static Text read_line(int fd) {
    Text line = {0};
    size_t room = 0;
    while (line.len < LONGEST_LINE) {
        if (line.len == room) {
            uint8_t *more = realloc(line.data, room = room ? room * 2 : 16384);
            if (!more) break;
            line.data = more;
        }
        const ssize_t n = recv(fd, line.data + line.len, room - line.len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        const uint8_t *end = memchr(line.data + line.len, '\n', (size_t)n);
        line.len += (size_t)n;
        if (end) {
            line.len = (size_t)(end - line.data);
            return line;
        }
    }
    free(line.data);
    return (Text){0};
}

static void set_limits(int fd, int seconds) {
    const struct timeval limit = {.tv_sec = seconds};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
}

static bool is_ours(int fd) {
    struct ucred who = {0};
    socklen_t size = sizeof who;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) == 0 && who.uid == geteuid();
}

// One caller at a time: whoever comes next waits in the socket's queue.
static void *serve(void *context) {
    name_thread("livebeat agents");
    for (;;) {
        struct pollfd both[2] = {{listener, POLLIN, 0}, {stop, POLLIN, 0}};
        if (poll(both, 2, -1) < 0 && errno != EINTR) return NULL;
        if (both[1].revents) return NULL;
        if (!(both[0].revents & POLLIN)) continue;
        const int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) continue;
        set_limits(fd, 5);
        Text line = is_ours(fd) ? read_line(fd) : (Text){0};
        if (line.data) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += ANSWER_SECONDS;
            pthread_mutex_lock(&lock);
            question = line;
            answer = (Text){0};
            asked = true;
            taken = false;
            while (!answer.data && !stopping && pthread_cond_timedwait(&answered, &lock, &until) == 0) {}
            const Text reply = answer;
            asked = taken = false;
            question = answer = (Text){0};
            pthread_mutex_unlock(&lock);
            if (reply.data) send_all(fd, reply.data, reply.len);
            free(reply.data);
            free(line.data);
        }
        close(fd);
    }
}

uint64_t viz_agent_open(void) {
    if (!find_place()) {
        viz_fail("the path of the socket for agents is too long");
        return 0;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const bool taken_already = connect(fd, (struct sockaddr *)&place, sizeof place) == 0;
    close(fd);
    if (taken_already) {
        viz_fail("agents already talk to another open Livebeat");
        return 0;
    }
    unlink(place.sun_path); // left behind by one that did not end well
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    stop = eventfd(0, EFD_CLOEXEC);
    stopping = false;
    listener = fd;
    // Nobody can connect before `listen`, and by then it belongs to this user alone.
    if (fd < 0 || stop < 0 || bind(fd, (struct sockaddr *)&place, sizeof place) != 0 || chmod(place.sun_path, 0600) != 0 || listen(fd, 8) != 0 || pthread_create(&server, NULL, serve, NULL) != 0) {
        viz_fail("agents cannot connect: %s", strerror(errno));
        if (fd >= 0) close(fd);
        if (stop >= 0) close(stop);
        listener = stop = -1;
        return 0;
    }
    return 1;
}

void viz_agent_close(void) {
    if (listener < 0) return;
    pthread_mutex_lock(&lock);
    stopping = true;
    pthread_cond_signal(&answered);
    pthread_mutex_unlock(&lock);
    eventfd_write(stop, 1);
    pthread_join(server, NULL);
    close(listener);
    close(stop);
    listener = stop = -1;
    unlink(place.sun_path);
}

uint64_t viz_agent_take(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&lock);
    size_t len = 0;
    if (asked && !taken && question.len <= cap) {
        len = question.len;
        memcpy(out, question.data, len);
        taken = true;
    } else if (asked && !taken && cap > 0) {
        len = question.len; // tells how much room it needs
    }
    pthread_mutex_unlock(&lock);
    return len;
}

void viz_agent_answer(const uint8_t *text, size_t len) {
    pthread_mutex_lock(&lock);
    if (asked && taken && !answer.data && (answer.data = malloc(len + 1))) {
        memcpy(answer.data, text, len);
        answer.data[len] = '\n';
        answer.len = len + 1;
        pthread_cond_signal(&answered);
    }
    pthread_mutex_unlock(&lock);
}

uint64_t viz_agent_ask(const uint8_t *text, size_t len, uint8_t *out, size_t cap) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (!find_place() || fd < 0 || connect(fd, (struct sockaddr *)&place, sizeof place) != 0 || !is_ours(fd)) {
        if (fd >= 0) close(fd);
        viz_fail("Livebeat is not open");
        return 0;
    }
    set_limits(fd, ANSWER_SECONDS + 10);
    const Text reply = send_all(fd, text, len) && send_all(fd, (const uint8_t *)"\n", 1) ? read_line(fd) : (Text){0};
    close(fd);
    const bool ok = reply.data && reply.len <= cap;
    if (ok) memcpy(out, reply.data, reply.len);
    else viz_fail("Livebeat did not answer; it may be showing a file window, or it was closed");
    free(reply.data);
    return ok ? reply.len : 0;
}

uint64_t viz_program(uint8_t *out, size_t cap) {
    char path[4096];
    const ssize_t len = readlink("/proc/self/exe", path, sizeof path);
    if (len <= 0 || (size_t)len >= sizeof path || (size_t)len > cap) return 0;
    memcpy(out, path, (size_t)len);
    return (uint64_t)len;
}

uint64_t viz_enter_folder(const uint8_t *path, size_t path_len) {
    char *folder = text_of(path, path_len);
    const bool ok = folder && chdir(folder) == 0;
    if (!ok) viz_fail("could not enter the project folder: %s", strerror(errno));
    free(folder);
    return ok;
}
