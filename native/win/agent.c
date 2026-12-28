// The door between the open app and `livebeat mcp`: one line of JSON in, one line back, over a pipe that only this
// user can open. The twin of ../mac/agent.m.
#include "win.h"

#include <process.h>
#include <sddl.h>
#include <stdio.h>

enum { LONGEST_LINE = 4 << 20, ANSWER_SECONDS = 90, PIECE = 1 << 16 };

static SRWLOCK lock = SRWLOCK_INIT; // guards the question and its answer
static CONDITION_VARIABLE answered = CONDITION_VARIABLE_INIT;
typedef struct { uint8_t *data; size_t len; } Text;
static Text question, answer;
static bool asked, taken; // a question waits, and the window has it
static HANDLE listener = INVALID_HANDLE_VALUE, stopping, server;

// The user a process belongs to, as text. LocalFree it.
static wchar_t *user_of(HANDLE process) {
    HANDLE token = NULL;
    union { TOKEN_USER user; uint8_t room[256]; } about;
    DWORD len = 0;
    wchar_t *text = NULL;
    if (OpenProcessToken(process, TOKEN_QUERY, &token) && GetTokenInformation(token, TokenUser, &about, sizeof about, &len)) ConvertSidToStringSidW(about.user.User.Sid, &text);
    if (token) CloseHandle(token);
    return text;
}

static bool find_place(wchar_t *place, size_t room, wchar_t **user) {
    wchar_t other[128];
    const DWORD len = GetEnvironmentVariableW(L"LIVEBEAT_SOCKET", other, COUNT(other));
    *user = user_of(GetCurrentProcess());
    if (!*user || len >= COUNT(other)) return false;
    for (DWORD i = 0; i < len; i++) if (other[i] == L'\\' || other[i] == L'/' || other[i] == L':') other[i] = L'-'; // it may be a path
    return swprintf(place, room, L"\\\\.\\pipe\\livebeat-%ls%ls%ls", *user, len ? L"-" : L"", len ? other : L"") > 0;
}

// Waits for a transfer on its way, no longer than `ms`, nor once the app closes. Returns how much came through.
static DWORD finish(HANDLE pipe, OVERLAPPED *way, bool started, DWORD ms) {
    DWORD count = 0;
    if (!started && GetLastError() != ERROR_IO_PENDING) return 0;
    const HANDLE both[2] = {way->hEvent, stopping};
    if (WaitForMultipleObjects(stopping ? 2 : 1, both, FALSE, ms) != WAIT_OBJECT_0) CancelIoEx(pipe, way);
    return GetOverlappedResult(pipe, way, &count, TRUE) ? count : 0;
}

static bool send_all(HANDLE pipe, const uint8_t *data, size_t len, DWORD ms) {
    OVERLAPPED way = {.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)};
    while (len > 0) {
        ResetEvent(way.hEvent);
        const DWORD sent = finish(pipe, &way, WriteFile(pipe, data, (DWORD)MIN(len, PIECE), NULL, &way), ms);
        if (sent == 0) break;
        data += sent;
        len -= sent;
    }
    CloseHandle(way.hEvent);
    return len == 0;
}

// Reads up to the first newline; no data when that does not come.
static Text read_line(HANDLE pipe, DWORD ms) {
    OVERLAPPED way = {.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)};
    Text line = {0};
    bool whole = false;
    while (!whole && line.len < LONGEST_LINE) {
        uint8_t *more = realloc(line.data, line.len + PIECE);
        if (!more) break;
        line.data = more;
        ResetEvent(way.hEvent);
        const DWORD got = finish(pipe, &way, ReadFile(pipe, line.data + line.len, PIECE, NULL, &way), ms);
        if (got == 0) break;
        const uint8_t *end = memchr(line.data + line.len, '\n', got);
        whole = end;
        line.len = end ? (size_t)(end - line.data) : line.len + got;
    }
    CloseHandle(way.hEvent);
    if (whole) return line;
    free(line.data);
    return (Text){0};
}

// One caller at a time: whoever comes next waits for the pipe.
static unsigned __stdcall serve(void *unused) {
    SetThreadDescription(GetCurrentThread(), L"livebeat agents");
    OVERLAPPED way = {.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)};
    while (WaitForSingleObject(stopping, 0) != WAIT_OBJECT_0) {
        ResetEvent(way.hEvent);
        const bool came = ConnectNamedPipe(listener, &way) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (!came) {
            finish(listener, &way, false, INFINITE);
            DWORD none;
            if (!GetOverlappedResult(listener, &way, &none, FALSE)) {
                DisconnectNamedPipe(listener);
                continue;
            }
        }
        Text line = read_line(listener, 5000);
        if (line.data) {
            const double until = seconds_now() + ANSWER_SECONDS;
            AcquireSRWLockExclusive(&lock);
            question = line;
            asked = true;
            taken = false;
            for (double left; !answer.data && (left = until - seconds_now()) > 0.0 && WaitForSingleObject(stopping, 0) != WAIT_OBJECT_0;) SleepConditionVariableSRW(&answered, &lock, (DWORD)MIN(left * 1000.0, 200.0) + 1, 0);
            const Text reply = answer;
            asked = taken = false;
            question = answer = (Text){0};
            ReleaseSRWLockExclusive(&lock);
            // Hanging up would take back what was not read yet.
            if (reply.data && send_all(listener, reply.data, reply.len, 5000)) free(read_line(listener, 5000).data);
            free(reply.data);
            free(line.data);
        }
        DisconnectNamedPipe(listener);
    }
    CloseHandle(way.hEvent);
    return 0;
}

uint64_t viz_agent_open(void) {
    wchar_t place[256], *user = NULL, rights[256];
    SECURITY_ATTRIBUTES mine = {.nLength = sizeof mine};
    if (!find_place(place, COUNT(place), &user)) {
        LocalFree(user);
        viz_fail("agents cannot connect: the pipe's name is too long");
        return 0;
    }
    swprintf(rights, COUNT(rights), L"D:P(A;;GA;;;%ls)", user);
    LocalFree(user);
    DWORD wrong = ERROR_SUCCESS;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(rights, SDDL_REVISION_1, &mine.lpSecurityDescriptor, NULL)) {
        listener = CreateNamedPipeW(place, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, PIECE, PIECE, 0, &mine);
    }
    if (listener == INVALID_HANDLE_VALUE) wrong = GetLastError();
    LocalFree(mine.lpSecurityDescriptor);
    if (wrong == ERROR_ACCESS_DENIED || wrong == ERROR_PIPE_BUSY) {
        viz_fail("agents already talk to another open Livebeat");
        return 0;
    }
    if (!wrong) {
        stopping = CreateEventW(NULL, TRUE, FALSE, NULL);
        server = (HANDLE)_beginthreadex(NULL, 0, serve, NULL, 0, NULL);
        if (server) return 1;
        CloseHandle(listener);
        listener = INVALID_HANDLE_VALUE;
        wrong = ERROR_NOT_ENOUGH_MEMORY;
    }
    viz_fail("agents cannot connect: %s", what_failed(HRESULT_FROM_WIN32(wrong)));
    return 0;
}

void viz_agent_close(void) {
    if (listener == INVALID_HANDLE_VALUE) return;
    SetEvent(stopping);
    WakeAllConditionVariable(&answered);
    WaitForSingleObject(server, INFINITE);
    CloseHandle(server);
    CloseHandle(listener);
    CloseHandle(stopping);
    listener = INVALID_HANDLE_VALUE;
    server = stopping = NULL;
}

uint64_t viz_agent_take(uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&lock);
    size_t len = 0;
    if (asked && !taken && question.len <= cap) {
        len = question.len;
        memcpy(out, question.data, len);
        taken = true;
    } else if (asked && !taken && cap > 0) {
        len = question.len; // tells how much room it needs
    }
    ReleaseSRWLockExclusive(&lock);
    return len;
}

void viz_agent_answer(const uint8_t *text, size_t len) {
    AcquireSRWLockExclusive(&lock);
    if (asked && taken && !answer.data && (answer.data = malloc(len + 1))) {
        memcpy(answer.data, text, len);
        answer.data[len] = '\n';
        answer.len = len + 1;
        WakeAllConditionVariable(&answered);
    }
    ReleaseSRWLockExclusive(&lock);
}

// Whether the other end is this user's as well: anyone may make a pipe of our name while the app is closed.
static bool is_ours(HANDLE pipe, const wchar_t *user) {
    ULONG id = 0;
    HANDLE process = GetNamedPipeServerProcessId(pipe, &id) ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id) : NULL;
    wchar_t *other = process ? user_of(process) : NULL;
    const bool ours = other && wcscmp(other, user) == 0;
    LocalFree(other);
    if (process) CloseHandle(process);
    return ours;
}

uint64_t viz_agent_ask(const uint8_t *text, size_t len, uint8_t *out, size_t cap) {
    wchar_t place[256], *user = NULL;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    const bool named = find_place(place, COUNT(place), &user);
    // While another agent is being answered the pipe is busy.
    for (double until = seconds_now() + ANSWER_SECONDS; named && seconds_now() < until;) {
        pipe = CreateFileW(place, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
        if (pipe != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) break;
        WaitNamedPipeW(place, 1000);
    }
    const bool open = pipe != INVALID_HANDLE_VALUE && is_ours(pipe, user);
    LocalFree(user);
    uint64_t got = 0;
    if (!open) viz_fail("Livebeat is not open");
    else {
        const DWORD ms = (ANSWER_SECONDS + 10) * 1000;
        const Text reply = send_all(pipe, text, len, ms) && send_all(pipe, (const uint8_t *)"\n", 1, ms) ? read_line(pipe, ms) : (Text){0};
        if (!reply.data || reply.len > cap) viz_fail("Livebeat did not answer; it may be showing a file window, or it was closed");
        else {
            memcpy(out, reply.data, reply.len);
            got = reply.len;
        }
        free(reply.data);
    }
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    return got;
}
