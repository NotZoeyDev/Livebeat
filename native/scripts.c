// Runs the scripts of Script nodes, the same on every system. Each node has a thread that waits for it to be asked, and
// the script runs in a process of its own: one that hangs, crashes or takes long never holds up a frame.
//
// That process is an interpreter with a small host, below, which reads a line with `x y` for every run, runs the script and
// ends what it gave with BREAK, a status and a new line. A script that starts anew each time is one whose process ends then.
#include "viz.h"

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCRIPTS = 32, LONGEST_TEXT = 4096, LONGEST_PROBLEM = 1024, BREAK = 0x1e };
enum { APPLESCRIPT, JAVASCRIPT, POWERSHELL, SHELL }; // in the order of LANGUAGES in scripts.blood
enum { SLICE_MS = 50, NEWS_MS = 100 }; // how soon a run notices that nobody wants it any more, and how often a text may change

#ifndef _WIN32
// A line and `eval` rather than a file, so nothing is left on the disk. What reads its input finds none.
static const char SHELL_HOST[] =
    "while read -r x y; do\n"
    "export x y\n"
    "eval \"$LIVEBEAT_SCRIPT\" </dev/null\n"
    "printf '\\036%s\\n' \"$?\"\n"
    "done\n";
#endif

#ifdef __APPLE__
// AppleScript runs through this as well: `osascript` alone takes as long to start as many scripts take to run.
static const char OSA_HOST[] =
    "ObjC.import('Foundation');\n"
    "function run() {\n"
    "  const env = $.NSProcessInfo.processInfo.environment;\n"
    "  const source = env.objectForKey('LIVEBEAT_SCRIPT').js, apple = env.objectForKey('LIVEBEAT_LANGUAGE').js == 'applescript';\n"
    "  const from = $.NSFileHandle.fileHandleWithStandardInput, to = $.NSFileHandle.fileHandleWithStandardOutput;\n"
    "  const wrong = $.NSFileHandle.fileHandleWithStandardError;\n"
    "  const say = (file, text) => file.writeData($(text).dataUsingEncoding(4));\n"
    "  const code = text => [...text].reduce((sum, c) => sum * 256 + c.charCodeAt(0), 0);\n"
    "  const read = d => {\n"
    "    const type = d.descriptorType;\n"
    "    if (type == code('null') || type == code('msng')) return '';\n"
    "    if (type == code('doub') || type == code('sing')) return String(d.doubleValue);\n"
    "    if (type == code('list')) { const all = []; for (let i = 1; i <= d.numberOfItems; i++) all.push(read(d.descriptorAtIndex(i))); return all.join(', '); }\n"
    "    const text = d.stringValue;\n"
    "    return text.isNil() || text.js == 'msng' ? '' : text.js;\n"
    "  };\n"
    "  const show = v => {\n"
    "    if (v === undefined || v === null) return '';\n"
    "    if (Array.isArray(v)) return v.map(show).join(', ');\n"
    "    const plain = typeof v == 'function' || typeof v == 'object' ? ObjC.deepUnwrap(v) : v;\n"
    "    return plain !== undefined && plain !== null && typeof plain == 'object' ? JSON.stringify(plain) : String(plain === undefined ? v : plain);\n"
    "  };\n"
    "  let ready;\n"
    "  const go = (x, y) => {\n"
    "    if (!apple) return show((ready = ready || new Function('x', 'y', source))(x, y));\n"
    "    ready = ready || $.NSAppleScript.alloc.initWithSource($(source));\n"
    "    const event = $.NSAppleEventDescriptor.appleEventWithEventClassEventIDTargetDescriptorReturnIDTransactionID(code('aevt'), code('oapp'), $.NSAppleEventDescriptor.nullDescriptor, -1, 0);\n"
    "    const given = $.NSAppleEventDescriptor.listDescriptor;\n"
    "    given.insertDescriptorAtIndex($.NSAppleEventDescriptor.descriptorWithDouble(x), 1);\n"
    "    given.insertDescriptorAtIndex($.NSAppleEventDescriptor.descriptorWithDouble(y), 2);\n"
    "    event.setParamDescriptorForKeyword(given, code('----'));\n"
    "    const error = $();\n"
    "    const result = ready.executeAppleEventError(event, error);\n"
    "    if (!result.isNil()) return read(result);\n"
    "    const part = name => { const v = error.isNil() ? $() : error.objectForKey(name); return v.isNil() ? '' : String(ObjC.unwrap(v)); };\n"
    "    throw new Error((part('NSAppleScriptErrorMessage') || 'it failed') + ' (' + part('NSAppleScriptErrorNumber') + ')');\n"
    "  };\n"
    "  let rest = '';\n"
    "  for (;;) {\n"
    "    const data = from.availableData;\n"
    "    if (data.length == 0) return;\n"
    "    rest += $.NSString.alloc.initWithDataEncoding(data, 4).js;\n"
    "    for (let end; (end = rest.indexOf('\\n')) >= 0;) {\n"
    "      const [x, y] = rest.slice(0, end).split(' ').map(Number);\n"
    "      rest = rest.slice(end + 1);\n"
    "      let text = '', status = 0;\n"
    "      try { text = go(x, y).split('\\x1e').join(' '); } catch (e) { status = 1; say(wrong, e && e.message ? e.message : String(e)); }\n"
    "      say(to, text + '\\x1e' + status + '\\n');\n"
    "    }\n"
    "  }\n"
    "}\n";
#endif

#ifdef _WIN32
// Without double quotes, as it goes into a command line in some. The script is dotted, so it keeps its variables.
static const wchar_t POWERSHELL_HOST[] =
    L"$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue';"
    L"[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false;"
    L"$livebeat = @{ culture = [Globalization.CultureInfo]::InvariantCulture; run = $null };"
    L"while ($null -ne ($livebeat.line = [Console]::In.ReadLine())) {"
    L" $livebeat.given = $livebeat.line.Split(' '); $livebeat.status = 0; $livebeat.text = '';"
    L" $x = [double]::Parse($livebeat.given[0], $livebeat.culture); $y = [double]::Parse($livebeat.given[1], $livebeat.culture);"
    L" try {"
    L"  if ($null -eq $livebeat.run) { $livebeat.run = [ScriptBlock]::Create($env:LIVEBEAT_SCRIPT) }"
    L"  $livebeat.text = (@(. $livebeat.run) | ForEach-Object { if ($_ -is [IFormattable]) { [string]::Format($livebeat.culture, '{0}', $_) } else { ($_ | Out-String).Trim() } }) -join [string][char]10"
    L" } catch { $livebeat.status = 1; [Console]::Error.Write($_.ToString()); [Console]::Error.Flush() }"
    L" [Console]::Out.Write($livebeat.text.Replace([string][char]30, ' ') + [char]30 + $livebeat.status + [char]10); [Console]::Out.Flush()"
    L"}";
#endif

// ── What each system does ──
//
// `Child` is a running host. `child_read` waits up to `ms` and returns how many bytes came, 0 for none yet and -1 once
// there is nothing more to come. `child_close` ends the process with all it started, and returns the status it ended with.

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef SRWLOCK Lock;
typedef CONDITION_VARIABLE Bell;
#define LOCK_INIT SRWLOCK_INIT
#define lock_take AcquireSRWLockExclusive
#define lock_leave ReleaseSRWLockExclusive
#define bell_ring WakeConditionVariable
static void bell_wait(Bell *bell, Lock *lock) { SleepConditionVariableSRW(bell, lock, INFINITE, 0); }
static uint64_t now_ms(void) { return GetTickCount64(); }
static void rest_ms(int ms) { Sleep((DWORD)ms); }

typedef struct { bool open; HANDLE process, job, in, out, err; } Child;

static bool speaks(int language) { return language == POWERSHELL; }

static wchar_t *wide(const char *text) {
    const int len = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *out = malloc((size_t)(len > 0 ? len : 1) * sizeof *out);
    if (out && MultiByteToWideChar(CP_UTF8, 0, text, -1, out, len) == 0) out[0] = 0;
    return out;
}

// This program's variables and the script, one after another, as CreateProcessW wants them.
static wchar_t *variables(const char *script) {
    static const wchar_t name[] = L"LIVEBEAT_SCRIPT=";
    wchar_t *given = GetEnvironmentStringsW(), *text = wide(script);
    size_t len = 0;
    while (given && given[len]) len += wcslen(given + len) + 1;
    wchar_t *all = given && text ? calloc(len + wcslen(name) + wcslen(text) + 2, sizeof *all) : NULL;
    if (all) {
        memcpy(all, given, len * sizeof *all);
        wcscpy(all + len, name);
        wcscat(all + len, text);
    }
    if (given) FreeEnvironmentStringsW(given);
    free(text);
    return all;
}

static bool child_open(Child *c, int language, const char *script) {
    (void)language;
    *c = (Child){0};
    wchar_t system[MAX_PATH], line[4096];
    if (GetSystemDirectoryW(system, MAX_PATH) == 0) return false;
    swprintf(line, 4096, L"\"%ls\\WindowsPowerShell\\v1.0\\powershell.exe\" -NoLogo -NoProfile -NonInteractive -Command \"%ls\"", system, POWERSHELL_HOST);
    wchar_t *env = variables(script);
    SECURITY_ATTRIBUTES shared = {.nLength = sizeof shared, .bInheritHandle = TRUE};
    HANDLE theirs[3] = {0};
    bool ok = env && CreatePipe(&theirs[0], &c->in, &shared, 0) && CreatePipe(&c->out, &theirs[1], &shared, 0) && CreatePipe(&c->err, &theirs[2], &shared, 0);
    // Only the three ends meant for it, or it would hold on to files of the app.
    SIZE_T room = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &room);
    LPPROC_THREAD_ATTRIBUTE_LIST list = malloc(room);
    const bool listed = list && InitializeProcThreadAttributeList(list, 1, 0, &room);
    ok = ok && listed && SetHandleInformation(c->in, HANDLE_FLAG_INHERIT, 0) && SetHandleInformation(c->out, HANDLE_FLAG_INHERIT, 0) &&
         SetHandleInformation(c->err, HANDLE_FLAG_INHERIT, 0) && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, theirs, sizeof theirs, NULL, NULL);
    STARTUPINFOEXW start = {.StartupInfo = {.cb = sizeof start, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = theirs[0], .hStdOutput = theirs[1], .hStdError = theirs[2]}, .lpAttributeList = list};
    PROCESS_INFORMATION made = {0};
    ok = ok && CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, env, NULL, &start.StartupInfo, &made);
    if (ok) {
        // Everything it starts ends with it, also when the app goes down.
        c->job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {.BasicLimitInformation = {.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE}};
        SetInformationJobObject(c->job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        AssignProcessToJobObject(c->job, made.hProcess);
        ResumeThread(made.hThread);
        CloseHandle(made.hThread);
        c->process = made.hProcess;
    }
    if (listed) DeleteProcThreadAttributeList(list);
    free(list);
    free(env);
    for (int i = 0; i < 3; i++) if (theirs[i]) CloseHandle(theirs[i]);
    c->open = ok;
    if (!ok) {
        if (c->in) CloseHandle(c->in);
        if (c->out) CloseHandle(c->out);
        if (c->err) CloseHandle(c->err);
    }
    return ok;
}

static bool child_send(Child *c, const char *text, size_t len) {
    DWORD sent = 0;
    return WriteFile(c->in, text, (DWORD)len, &sent, NULL) && sent == len;
}

static int child_read(Child *c, char *out, size_t cap, int ms, bool *is_error) {
    for (const uint64_t until = now_ms() + (uint64_t)ms;;) {
        int gone = 0;
        for (int i = 0; i < 2; i++) {
            const HANDLE from = i ? c->out : c->err;
            DWORD there = 0, got = 0;
            if (!PeekNamedPipe(from, NULL, 0, NULL, &there, NULL)) { gone++; continue; }
            if (there == 0) continue;
            if (!ReadFile(from, out, (DWORD)(there < cap ? there : cap), &got, NULL)) { gone++; continue; }
            *is_error = i == 0;
            return (int)got;
        }
        if (gone == 2) return -1;
        if (now_ms() >= until) return 0;
        Sleep(1); // a pipe like this cannot be waited for
    }
}

static int child_close(Child *c, bool wait) {
    if (!c->open) return 0;
    DWORD code = 1;
    CloseHandle(c->in);
    if (wait) WaitForSingleObject(c->process, 1000);
    TerminateJobObject(c->job, 1);
    WaitForSingleObject(c->process, 1000);
    GetExitCodeProcess(c->process, &code);
    CloseHandle(c->process);
    CloseHandle(c->job);
    CloseHandle(c->out);
    CloseHandle(c->err);
    *c = (Child){0};
    return (int)code;
}

static DWORD WINAPI work(void *context);
static bool thread_start(void *context) {
    const HANDLE thread = CreateThread(NULL, 0, work, context, 0, NULL);
    if (thread) CloseHandle(thread);
    return thread != NULL;
}
#else
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef pthread_mutex_t Lock;
typedef pthread_cond_t Bell;
#define LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define lock_take pthread_mutex_lock
#define lock_leave pthread_mutex_unlock
#define bell_ring pthread_cond_signal
static void bell_wait(Bell *bell, Lock *lock) { pthread_cond_wait(bell, lock); }
static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
static void rest_ms(int ms) { nanosleep(&(struct timespec){.tv_nsec = ms * 1000000L}, NULL); }

typedef struct { bool open; pid_t pid; int in, out, err; } Child;

static bool speaks(int language) {
#ifdef __APPLE__
    if (language == APPLESCRIPT || language == JAVASCRIPT) return true;
#endif
    return language == SHELL;
}

static bool make_pipe(int ends[2]) {
#ifdef __linux__
    return pipe2(ends, O_CLOEXEC) == 0;
#else
    if (pipe(ends) != 0) return false;
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    return true;
#endif
}

static bool child_open(Child *c, int language, const char *script) {
    *c = (Child){0};
    char *args[6] = {"/bin/sh", "-c", NULL};
    const char *name = "shell";
#ifdef __APPLE__
    if (language != SHELL) {
        name = language == APPLESCRIPT ? "applescript" : "javascript";
        args[0] = "/usr/bin/osascript", args[1] = "-l", args[2] = "JavaScript", args[3] = "-e", args[4] = (char *)OSA_HOST;
    }
#endif
    if (language == SHELL) args[2] = (char *)SHELL_HOST;

    // As a variable and not an argument, which every user of the computer could read.
    size_t count = 0;
    while (environ[count]) count++;
    char **env = calloc(count + 3, sizeof *env), *text = NULL, *kind = NULL;
    if (!env || asprintf(&text, "LIVEBEAT_SCRIPT=%s", script) < 0) text = NULL;
    if (asprintf(&kind, "LIVEBEAT_LANGUAGE=%s", name) < 0) kind = NULL;
    int pipes[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
    bool ok = env && text && kind;
    for (int i = 0; i < 3 && ok; i++) ok = make_pipe(pipes[i]);
    if (ok) {
        memcpy(env, environ, count * sizeof *env);
        env[count] = text;
        env[count + 1] = kind;
        posix_spawn_file_actions_t files;
        posix_spawnattr_t how;
        posix_spawn_file_actions_init(&files);
        posix_spawnattr_init(&how);
        posix_spawn_file_actions_adddup2(&files, pipes[0][0], 0);
        posix_spawn_file_actions_adddup2(&files, pipes[1][1], 1);
        posix_spawn_file_actions_adddup2(&files, pipes[2][1], 2);
        sigset_t none, usual;
        sigemptyset(&none);
        sigemptyset(&usual);
        sigaddset(&usual, SIGPIPE);
        sigaddset(&usual, SIGINT);
        sigaddset(&usual, SIGTERM);
        posix_spawnattr_setsigmask(&how, &none);
        posix_spawnattr_setsigdefault(&how, &usual);
        posix_spawnattr_setpgroup(&how, 0); // a group of its own, to end it with all it started
        short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef __APPLE__
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
        posix_spawnattr_setflags(&how, flags);
        ok = posix_spawn(&c->pid, args[0], &files, &how, args, env) == 0;
        posix_spawnattr_destroy(&how);
        posix_spawn_file_actions_destroy(&files);
    }
    free(env);
    free(text);
    free(kind);
    const int theirs[3] = {pipes[0][0], pipes[1][1], pipes[2][1]}, ours[3] = {pipes[0][1], pipes[1][0], pipes[2][0]};
    for (int i = 0; i < 3; i++) {
        if (theirs[i] >= 0) close(theirs[i]);
        if (!ok && ours[i] >= 0) close(ours[i]);
    }
    c->in = ours[0], c->out = ours[1], c->err = ours[2];
    c->open = ok;
    return ok;
}

static bool child_send(Child *c, const char *text, size_t len) {
    ssize_t sent;
    do sent = write(c->in, text, len);
    while (sent < 0 && errno == EINTR);
    return sent == (ssize_t)len;
}

static int child_read(Child *c, char *out, size_t cap, int ms, bool *is_error) {
    struct pollfd both[2] = {{.fd = c->err, .events = POLLIN}, {.fd = c->out, .events = POLLIN}};
    if (poll(both, 2, ms) <= 0) return 0;
    int gone = 0;
    for (int i = 0; i < 2; i++) {
        if (both[i].revents == 0) continue;
        const ssize_t got = read(both[i].fd, out, cap);
        if (got > 0) {
            *is_error = i == 0;
            return (int)got;
        }
        gone++;
    }
    // One of them alone may close early, and would answer at once from then on.
    if (gone == 1) rest_ms(1);
    return gone == 2 ? -1 : 0;
}

static int child_close(Child *c, bool wait) {
    if (!c->open) return 0;
    int status = 0;
    close(c->in);
    pid_t done = 0;
    for (int i = 0; wait && i < 200 && (done = waitpid(c->pid, &status, WNOHANG)) == 0; i++) rest_ms(5);
    kill(-c->pid, SIGKILL);
    if (done == 0) while (waitpid(c->pid, &status, 0) < 0 && errno == EINTR) {}
    close(c->out);
    close(c->err);
    *c = (Child){0};
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void *work(void *context);
static bool thread_start(void *context) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, work, context) != 0) return false;
    pthread_detach(thread);
    return true;
}
#endif

// ── The scripts ──

typedef struct {
    bool used, started;
    uint64_t owner;
    // What it should run now, NULL for nothing. `turn` counts how often that changed.
    int language;
    bool stays;
    char *script;
    atomic_uint turn;
    // The next run. One asked for while another is on its way waits, and only the last of those counts.
    bool asked;
    float x, y, limit;
    atomic_bool alive; // its process may be there
    // What came of it. `shown` are the text on show and the one before it, `side` says which is which.
    bool running, failed, has_news;
    uint32_t runs, revision;
    float number;
    char newest[LONGEST_TEXT], shown[2][LONGEST_TEXT], problem[LONGEST_PROBLEM];
    int side;
    uint64_t shown_at;
} Script;

static Lock lock = LOCK_INIT; // guards all of them, and is never held while anything runs
static Script scripts[SCRIPTS];
static Bell bells[SCRIPTS];
#ifndef _WIN32
__attribute__((constructor)) static void make_bells(void) { for (int i = 0; i < SCRIPTS; i++) pthread_cond_init(&bells[i], NULL); }
#endif

typedef struct { char *text; size_t cap, len; } Gathered;
static void gather(Gathered *g, const char *part, size_t len) {
    if (len > g->cap - 1 - g->len) len = g->cap - 1 - g->len;
    memcpy(g->text + g->len, part, len);
    g->len += len;
    g->text[g->len] = 0;
}

// Leaves readable UTF-8 without spaces around it: what is none becomes a question mark, and a letter cut in two goes.
static void tidy(char *text) {
    uint8_t *from = (uint8_t *)text, *to = (uint8_t *)text;
    while (*from) {
        const int more = *from < 0x80 ? 0 : *from >= 0xC2 && *from < 0xE0 ? 1 : *from >= 0xE0 && *from < 0xF0 ? 2 : *from >= 0xF0 && *from < 0xF5 ? 3 : -1;
        int n = 0;
        while (n < more && (from[n + 1] & 0xC0) == 0x80) n++;
        const bool wrong = more < 0 || n < more || (*from == 0xE0 && from[1] < 0xA0) || (*from == 0xED && from[1] > 0x9F) || (*from == 0xF0 && from[1] < 0x90) || (*from == 0xF4 && from[1] > 0x8F);
        if (!wrong) {
            for (int i = 0; i <= more; i++) *to++ = *from++;
        } else if (more > 0 && n < more && from[n + 1] == 0) {
            break;
        } else {
            *to++ = '?';
            from++;
        }
    }
    while (to > (uint8_t *)text && to[-1] <= ' ') to--;
    *to = 0;
    size_t skip = 0;
    while (text[skip] && (uint8_t)text[skip] <= ' ') skip++;
    memmove(text, text + skip, strlen(text + skip) + 1);
}

static float number_in(const char *text) {
    if (strcmp(text, "true") == 0) return 1;
    char *end;
    const double number = strtod(text, &end);
    return end != text && *end == 0 && isfinite((float)number) ? (float)number : 0;
}

// Sends one run and waits for what it gives. Returns its status, or -1 when `why` says what went wrong. `over` is whether
// the process ended or has to.
static int run_once(Script *s, uint32_t turn, Child *c, float x, float y, float limit, Gathered *text, Gathered *why, bool *over) {
    char line[64], part[4096];
    const int len = snprintf(line, sizeof line, "%.6g %.6g\n", x, y);
    const uint64_t until = now_ms() + (uint64_t)(limit * 1000);
    *over = true;
    if (!child_send(c, line, (size_t)len)) return child_close(c, true);
    char status[16];
    size_t in_status = 0;
    bool ending = false;
    for (;;) {
        bool is_error = false;
        const int got = child_read(c, part, sizeof part, SLICE_MS, &is_error);
        if (atomic_load(&s->turn) != turn) return -1;
        if (got < 0) return child_close(c, true); // `exit` in a script ends its host, which is fine
        if (now_ms() >= until) {
            why->len = 0;
            char said[64];
            gather(why, said, (size_t)snprintf(said, sizeof said, "it took longer than %.3g seconds and was stopped", limit));
            return -1;
        }
        if (is_error) {
            gather(why, part, (size_t)got);
            continue;
        }
        for (int i = 0; i < got; i++) {
            if (!ending) {
                const char *end = memchr(part + i, BREAK, (size_t)(got - i));
                const int till = end ? (int)(end - part) : got;
                gather(text, part + i, (size_t)(till - i));
                ending = end != NULL;
                i = till;
            } else if (part[i] == '\n') {
                status[in_status] = 0;
                // What it said of a failure was there before this.
                for (int more; (more = child_read(c, part, sizeof part, 0, &is_error)) > 0;) if (is_error) gather(why, part, (size_t)more);
                *over = false;
                return atoi(status);
            } else if (in_status < sizeof status - 1) {
                status[in_status++] = part[i];
            }
        }
    }
}

// One script for as long as the app runs.
#ifdef _WIN32
static DWORD WINAPI work(void *context) {
#else
static void *work(void *context) {
    // A host that is gone should be an error to read, not the end of the app.
    sigset_t pipes;
    sigemptyset(&pipes);
    sigaddset(&pipes, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipes, NULL);
#endif
    Script *s = context;
    Bell *bell = &bells[s - scripts];
    Child child = {0};
    uint32_t turn = 0;
    static _Thread_local char given[LONGEST_TEXT], said[LONGEST_PROBLEM];
    lock_take(&lock);
    for (;;) {
        while (!s->asked && atomic_load(&s->turn) == turn) bell_wait(bell, &lock);
        if (atomic_load(&s->turn) != turn) {
            turn = atomic_load(&s->turn);
            lock_leave(&lock);
            child_close(&child, false);
            atomic_store(&s->alive, false);
            lock_take(&lock);
            continue;
        }
        s->asked = false;
        char *script = s->script ? strdup(s->script) : NULL;
        if (!script) continue;
        const int language = s->language;
        const bool stays = s->stays;
        const float x = s->x, y = s->y, limit = s->limit;
        s->running = true;
        atomic_store(&s->alive, true);
        lock_leave(&lock);

        Gathered text = {given, sizeof given, 0}, why = {said, sizeof said, 0};
        given[0] = said[0] = 0;
        bool over = true;
        int status = -1;
        if (!child.open && !child_open(&child, language, script)) gather(&why, "it could not be started", 23);
        else status = run_once(s, turn, &child, x, y, limit, &text, &why, &over);
        if (over || !stays) child_close(&child, false);
        free(script);
        tidy(given);
        tidy(said);

        lock_take(&lock);
        atomic_store(&s->alive, child.open);
        s->running = false;
        if (atomic_load(&s->turn) != turn) continue;
        s->runs++;
        s->failed = status != 0;
        if (s->failed) {
            if (said[0]) memcpy(s->problem, said, sizeof said);
            else snprintf(s->problem, sizeof s->problem, "it ended with the status %d", status);
            continue;
        }
        s->problem[0] = 0;
        s->number = number_in(given);
        if (strcmp(s->newest, given) != 0) {
            memcpy(s->newest, given, sizeof given);
            s->revision++;
            s->has_news = true;
        }
    }
}

static Script *at(uint64_t place) { return place < SCRIPTS && scripts[place].used ? &scripts[place] : NULL; }

static void halt(Script *s) {
    free(s->script);
    s->script = NULL;
    s->asked = false;
    atomic_fetch_add(&s->turn, 1);
    bell_ring(&bells[s - scripts]);
}

uint64_t viz_script_place(uint64_t owner) {
    lock_take(&lock);
    uint64_t place = UINT64_MAX;
    for (uint64_t i = 0; i < SCRIPTS && place == UINT64_MAX; i++) if (scripts[i].used && scripts[i].owner == owner) place = i;
    for (uint64_t i = 0; i < SCRIPTS && place == UINT64_MAX; i++) {
        if (scripts[i].used) continue;
        Script *s = &scripts[i];
        s->used = true;
        s->owner = owner;
        s->failed = s->has_news = false;
        s->runs = s->revision = 0;
        s->number = 0;
        s->side = 0;
        s->newest[0] = s->shown[0][0] = s->shown[1][0] = s->problem[0] = 0;
        place = i;
    }
    lock_leave(&lock);
    if (place == UINT64_MAX) viz_fail("a project runs at most %d scripts", SCRIPTS);
    return place;
}

uint64_t viz_script_set(uint64_t place, uint32_t language, uint32_t stays, const uint8_t *text, size_t len) {
    const bool wanted = len > 0;
    if (wanted && !speaks((int)language)) {
        viz_fail("this computer has no such scripts");
        return 0;
    }
    lock_take(&lock);
    Script *s = at(place);
    const bool same = s && (wanted ? s->script && s->language == (int)language && s->stays == (stays != 0) && strlen(s->script) == len && memcmp(s->script, text, len) == 0 : !s->script);
    bool ok = s != NULL;
    if (s && !same) {
        halt(s);
        s->failed = false;
        s->problem[0] = 0;
        if (wanted) {
            s->script = strndup((const char *)text, len);
            s->language = (int)language;
            s->stays = stays != 0;
            if (!s->started) s->started = thread_start(s);
            ok = s->script && s->started;
        }
    }
    lock_leave(&lock);
    if (!ok) viz_fail("the script could not be made ready");
    return ok ? 1 : 0;
}

void viz_script_keep(uint64_t places) {
    lock_take(&lock);
    for (int i = 0; i < SCRIPTS; i++) {
        if (!scripts[i].used || places >> i & 1) continue;
        halt(&scripts[i]);
        scripts[i].used = false;
    }
    lock_leave(&lock);
}

void viz_script_stop(void) {
    viz_script_keep(0);
    for (int tries = 0; tries < 200; tries++) {
        bool any = false;
        for (int i = 0; i < SCRIPTS; i++) any |= atomic_load(&scripts[i].alive);
        if (!any) return;
        rest_ms(5);
    }
}

void viz_script_fire(uint64_t place, const float *given, size_t count) {
    lock_take(&lock);
    Script *s = at(place);
    if (s && s->script && count >= 3) {
        s->x = given[0];
        s->y = given[1];
        s->limit = given[2];
        s->asked = true;
        bell_ring(&bells[place]);
    }
    lock_leave(&lock);
}

void viz_script_read(uint64_t place, float *out, size_t count) {
    memset(out, 0, count * sizeof *out);
    lock_take(&lock);
    const Script *s = at(place);
    if (s && count >= 6) {
        out[0] = s->number;
        out[1] = (float)(s->revision % (1 << 20));
        out[2] = (float)(s->runs % (1 << 20));
        out[3] = s->failed;
        out[4] = s->script ? (float)(atomic_load(&s->turn) % (1 << 20)) : 0;
        out[5] = s->running;
    }
    lock_leave(&lock);
}

uint64_t viz_script_news(uint64_t place) {
    const uint64_t now = now_ms();
    lock_take(&lock);
    Script *s = at(place);
    const bool news = s && s->has_news && now - s->shown_at >= NEWS_MS;
    if (news) {
        s->side ^= 1;
        memcpy(s->shown[s->side], s->newest, sizeof s->newest);
        s->has_news = false;
        s->shown_at = now;
    }
    lock_leave(&lock);
    return news;
}

uint64_t viz_script_side(uint64_t place) {
    lock_take(&lock);
    const Script *s = at(place);
    const uint64_t side = s ? (uint64_t)s->side : 0;
    lock_leave(&lock);
    return side;
}

uint64_t viz_script_text(uint64_t place, uint32_t which, uint8_t *out, size_t cap) {
    lock_take(&lock);
    const Script *s = at(place);
    const char *text = !s ? "" : which < 2 ? s->shown[which] : which == 2 ? s->newest : s->problem;
    const size_t len = strlen(text) <= cap ? strlen(text) : 0;
    memcpy(out, text, len);
    lock_leave(&lock);
    return len;
}

uint64_t viz_home(uint8_t *out, size_t cap) {
#ifdef _WIN32
    wchar_t wide[1024];
    const DWORD got = GetEnvironmentVariableW(L"USERPROFILE", wide, 1024);
    const int len = got > 0 && got < 1024 ? WideCharToMultiByte(CP_UTF8, 0, wide, (int)got, (char *)out, (int)cap, NULL, NULL) : 0;
    return len > 0 ? (uint64_t)len : 0;
#else
    const char *home = getenv("HOME");
    const size_t len = home ? strlen(home) : 0;
    if (len > cap) return 0;
    memcpy(out, home ? home : "", len);
    return len;
#endif
}
