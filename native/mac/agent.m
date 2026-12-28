// The door between the open app and `livebeat mcp`: one line of JSON in, one line back, over a socket
// that only this user can open. Also what a program needs to know to find and run itself.
#import "../viz.h"

#import <Foundation/Foundation.h>
#import <errno.h>
#import <mach-o/dyld.h>
#import <poll.h>
#import <pthread.h>
#import <sys/socket.h>
#import <sys/stat.h>
#import <sys/un.h>
#import <unistd.h>

enum { LONGEST_LINE = 4 << 20, ANSWER_SECONDS = 90 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // guards the question and its answer
static pthread_cond_t answered = PTHREAD_COND_INITIALIZER;
static NSData *question, *answer;
static bool asked, taken; // a question waits, and the window has it
static int listener = -1;
static struct sockaddr_un place;

static bool find_place(void) {
    const char *home = getenv("LIVEBEAT_SOCKET");
    place.sun_family = AF_UNIX;
    int len = home ? snprintf(place.sun_path, sizeof place.sun_path, "%s", home)
                   : snprintf(place.sun_path, sizeof place.sun_path, "%s/Library/Caches/livebeat.sock", NSHomeDirectory().UTF8String);
    return len > 0 && (size_t)len < sizeof place.sun_path;
}

static bool send_all(int fd, NSData *data) {
    const uint8_t *at = data.bytes;
    size_t left = data.length;
    while (left > 0) {
        ssize_t n = send(fd, at, left, 0);
        if (n <= 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n;
        left -= (size_t)n;
    }
    return true;
}

// Reads up to the first newline, nil when that does not come.
static NSData *read_line(int fd) {
    NSMutableData *line = [NSMutableData data];
    uint8_t part[16384];
    while (line.length < LONGEST_LINE) {
        ssize_t n = recv(fd, part, sizeof part, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return nil;
        uint8_t *end = memchr(part, '\n', (size_t)n);
        [line appendBytes:part length:end ? (size_t)(end - part) : (size_t)n];
        if (end) return line;
    }
    return nil;
}

static void no_sigpipe(int fd, int seconds) {
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
    struct timeval limit = {.tv_sec = seconds};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
}

// One caller at a time: whoever comes next waits in the socket's queue.
static void *serve(void *context) {
    pthread_setname_np("livebeat agents");
    for (;;) @autoreleasepool {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            return NULL;
        }
        no_sigpipe(fd, 5);
        uid_t user = (uid_t)-1;
        gid_t group;
        NSData *line = getpeereid(fd, &user, &group) == 0 && user == geteuid() ? read_line(fd) : nil;
        if (line) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += ANSWER_SECONDS;
            pthread_mutex_lock(&lock);
            question = line;
            answer = nil;
            asked = true;
            taken = false;
            while (!answer && pthread_cond_timedwait(&answered, &lock, &until) == 0) {}
            NSData *reply = answer;
            asked = taken = false;
            question = answer = nil;
            pthread_mutex_unlock(&lock);
            if (reply) send_all(fd, reply);
        }
        close(fd);
    }
}

uint64_t viz_agent_open(void) {
    if (!find_place()) {
        viz_fail("the home folder's path is too long for a socket");
        return 0;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(fd, (struct sockaddr *)&place, sizeof place) == 0) {
        close(fd);
        viz_fail("agents already talk to another open Livebeat");
        return 0;
    }
    close(fd);
    unlink(place.sun_path); // left behind by one that did not end well
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    mode_t before = umask(0177);
    bool ok = fd >= 0 && bind(fd, (struct sockaddr *)&place, sizeof place) == 0 && listen(fd, 8) == 0;
    umask(before);
    pthread_t thread;
    listener = fd;
    if (!ok || pthread_create(&thread, NULL, serve, NULL) != 0) {
        viz_fail("agents cannot connect: %s", strerror(errno));
        if (fd >= 0) close(fd);
        listener = -1;
        return 0;
    }
    pthread_detach(thread);
    return 1;
}

void viz_agent_close(void) {
    if (listener < 0) return;
    close(listener);
    listener = -1;
    unlink(place.sun_path);
}

uint64_t viz_agent_take(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&lock);
    size_t len = 0;
    if (asked && !taken && question.length <= cap) {
        len = question.length;
        memcpy(out, question.bytes, len);
        taken = true;
    } else if (asked && !taken && cap > 0) {
        len = question.length; // tells how much room it needs
    }
    pthread_mutex_unlock(&lock);
    return len;
}

void viz_agent_answer(const uint8_t *text, size_t len) {
    pthread_mutex_lock(&lock);
    if (asked && taken) {
        NSMutableData *line = [NSMutableData dataWithBytes:text length:len];
        [line appendBytes:"\n" length:1];
        answer = line;
        pthread_cond_signal(&answered);
    }
    pthread_mutex_unlock(&lock);
}

uint64_t viz_agent_ask(const uint8_t *text, size_t len, uint8_t *out, size_t cap) {
    @autoreleasepool {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (!find_place() || fd < 0 || connect(fd, (struct sockaddr *)&place, sizeof place) != 0) {
            if (fd >= 0) close(fd);
            viz_fail("Livebeat is not open");
            return 0;
        }
        no_sigpipe(fd, ANSWER_SECONDS + 10);
        NSMutableData *line = [NSMutableData dataWithBytes:text length:len];
        [line appendBytes:"\n" length:1];
        NSData *reply = send_all(fd, line) ? read_line(fd) : nil;
        close(fd);
        if (!reply || reply.length > cap) {
            viz_fail("Livebeat did not answer; it may be showing a file window, or it was closed");
            return 0;
        }
        memcpy(out, reply.bytes, reply.length);
        return reply.length;
    }
}

uint64_t viz_program(uint8_t *out, size_t cap) {
    char path[4096], whole[4096];
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) != 0 || !realpath(path, whole) || strlen(whole) > cap) return 0;
    memcpy(out, whole, strlen(whole));
    return strlen(whole);
}

uint64_t viz_enter_folder(const uint8_t *path, size_t path_len) {
    @autoreleasepool {
        if (chdir(viz_string(path, path_len).fileSystemRepresentation) == 0) return 1;
        viz_fail("could not enter the project folder: %s", strerror(errno));
        return 0;
    }
}
