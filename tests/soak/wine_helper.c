/* A helper for running the soak (tests/soak/soak.py --wine) against the
 * Windows build of the player under Wine. Built with llvm-mingw (the
 * toolchain scripts/wine/build-and-test.sh fetches):
 *
 *   x86_64-w64-mingw32-clang -O1 -o wine_helper.exe tests/soak/wine_helper.c -lws2_32 -lpsapi
 *
 * Under Wine, the player's mpv IPC is a Windows named pipe, which Linux
 * programs can't open, and the player's handles live in Wine's server, not
 * in /proc. So:
 *
 *   wine_helper.exe bridge <pipe name> <port>
 *       Listens on 127.0.0.1:<port>, takes one connection, opens the named
 *       pipe (\\.\pipe\<pipe name>, waiting up to 30 s for it) and relays
 *       bytes both ways until either side closes. Prints "listening" once it
 *       listens and "connected" once both sides are open.
 *
 *   wine_helper.exe probe
 *       For each line read on stdin (an image name, e.g. VideoPlayer.exe),
 *       prints one line of JSON: every process of that name with its
 *       Windows pid, private bytes, working set, handle count, GDI and USER
 *       objects and threads, as Windows' own calls report them (Task
 *       Manager's numbers). A value Wine can't give is null.
 *
 *   wine_helper.exe hold <handles> <megabytes>
 *       Opens that many event handles and commits and touches that much
 *       memory, prints "held <pid>", then waits for a line on stdin: a known
 *       load, to check that probe's numbers move under Wine.
 */
#define WIN32_LEAN_AND_MEAN
#define PSAPI_VERSION 2
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------- bridge -- */

struct relay {
    HANDLE pipe;
    SOCKET sock;
};

static DWORD WINAPI pipe_to_sock(LPVOID p)
{
    struct relay *r = p;
    char buf[65536];
    OVERLAPPED ov;
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (;;) {
        DWORD got = 0;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = ev;
        ResetEvent(ev);
        if (!ReadFile(r->pipe, buf, sizeof buf, NULL, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING)
                break;
        }
        if (!GetOverlappedResult(r->pipe, &ov, &got, TRUE)) {
            if (GetLastError() != ERROR_MORE_DATA)
                break;
        }
        if (got == 0)
            continue;
        DWORD off = 0;
        while (off < got) {
            int n = send(r->sock, buf + off, (int)(got - off), 0);
            if (n <= 0)
                goto done;
            off += (DWORD)n;
        }
    }
done:
    shutdown(r->sock, SD_BOTH);
    return 0;
}

static DWORD WINAPI sock_to_pipe(LPVOID p)
{
    struct relay *r = p;
    char buf[65536];
    OVERLAPPED ov;
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (;;) {
        int n = recv(r->sock, buf, sizeof buf, 0);
        if (n <= 0)
            break;
        DWORD put = 0;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = ev;
        ResetEvent(ev);
        if (!WriteFile(r->pipe, buf, (DWORD)n, NULL, &ov) && GetLastError() != ERROR_IO_PENDING)
            break;
        if (!GetOverlappedResult(r->pipe, &ov, &put, TRUE))
            break;
    }
    CancelIoEx(r->pipe, NULL);
    return 0;
}

static int bridge(const char *name, int port)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) {
        fprintf(stderr, "WSAStartup failed\n");
        return 2;
    }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) {
        fprintf(stderr, "can't listen on port %d: %d\n", port, WSAGetLastError());
        return 2;
    }
    printf("listening\n");
    fflush(stdout);
    SOCKET s = accept(ls, NULL, NULL);
    closesocket(ls);
    if (s == INVALID_SOCKET)
        return 2;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);

    char path[512];
    snprintf(path, sizeof path, "\\\\.\\pipe\\%s", name);
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 300 && h == INVALID_HANDLE_VALUE; i++) {
        h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_PIPE_BUSY)
                WaitNamedPipeA(path, 1000);
            else
                Sleep(100);
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "can't open %s: %lu\n", path, GetLastError());
        closesocket(s);
        return 3;
    }
    printf("connected\n");
    fflush(stdout);
    struct relay r = {h, s};
    HANDLE t[2];
    t[0] = CreateThread(NULL, 0, pipe_to_sock, &r, 0, NULL);
    t[1] = CreateThread(NULL, 0, sock_to_pipe, &r, 0, NULL);
    WaitForMultipleObjects(2, t, FALSE, INFINITE);
    CancelIoEx(h, NULL);
    shutdown(s, SD_BOTH);
    WaitForMultipleObjects(2, t, TRUE, 3000);
    CloseHandle(h);
    closesocket(s);
    return 0;
}

/* -------------------------------------------------------------- probe -- */

/* Handles per process, from the system's handle table
 * (NtQuerySystemInformation, SystemExtendedHandleInformation = 64): Wine
 * 9.0's GetProcessHandleCount answers 0 for every process, while its
 * server does list each handle here. */
typedef LONG(WINAPI *query_fn)(ULONG, PVOID, ULONG, PULONG);
typedef struct {
    PVOID object;
    ULONG_PTR pid;
    ULONG_PTR handle;
    ULONG access;
    USHORT backtrace;
    USHORT type;
    ULONG attributes;
    ULONG reserved;
} handle_entry;
typedef struct {
    ULONG_PTR count;
    ULONG_PTR reserved;
    handle_entry h[1];
} handle_table;

static BYTE *table_buf;
static ULONG table_size = 1 << 20;

static int handles_of(DWORD pid, unsigned long long *count)
{
    static query_fn q;
    if (!q)
        q = (query_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    if (!q)
        return 0;
    for (int tries = 0; tries < 8; tries++) {
        if (!table_buf)
            table_buf = malloc(table_size);
        ULONG need = 0;
        LONG st = q(64, table_buf, table_size, &need);
        if (st == 0) {
            handle_table *t = (handle_table *)table_buf;
            unsigned long long n = 0;
            for (ULONG_PTR i = 0; i < t->count; i++)
                if (t->h[i].pid == pid)
                    n++;
            *count = n;
            return 1;
        }
        if (st != (LONG)0xC0000004L)   /* STATUS_INFO_LENGTH_MISMATCH */
            return 0;
        free(table_buf);
        table_buf = NULL;
        table_size = (need > table_size ? need : table_size) * 2;
    }
    return 0;
}

static void print_num(const char *key, int ok, unsigned long long v, int *first)
{
    printf("%s\"%s\": ", *first ? "" : ", ", key);
    *first = 0;
    if (ok)
        printf("%llu", v);
    else
        printf("null");
}

static void probe_one(const char *image)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof pe;
    int any = 0;
    printf("[");
    if (snap != INVALID_HANDLE_VALUE && Process32First(snap, &pe)) {
        do {
            if (_stricmp(pe.szExeFile, image) != 0)
                continue;
            HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
            if (!p)
                p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            PROCESS_MEMORY_COUNTERS_EX m;
            memset(&m, 0, sizeof m);
            m.cb = sizeof m;
            int mem = p && GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
            DWORD handles = 0;
            int hok = p && GetProcessHandleCount(p, &handles);
            unsigned long long table = 0;
            int tok = handles_of(pe.th32ProcessID, &table);
            DWORD gdi = p ? GetGuiResources(p, GR_GDIOBJECTS) : 0;
            DWORD user = p ? GetGuiResources(p, GR_USEROBJECTS) : 0;
            int first = 1;
            printf("%s{", any ? ", " : "");
            any = 1;
            print_num("pid", 1, pe.th32ProcessID, &first);
            print_num("private_kb", mem, m.PrivateUsage / 1024, &first);
            print_num("working_set_kb", mem, m.WorkingSetSize / 1024, &first);
            print_num("peak_working_set_kb", mem, m.PeakWorkingSetSize / 1024, &first);
            print_num("pagefile_kb", mem, m.PagefileUsage / 1024, &first);
            print_num("handles", hok, handles, &first);
            print_num("handles_in_table", tok, table, &first);
            print_num("gdi", p != NULL, gdi, &first);
            print_num("user", p != NULL, user, &first);
            print_num("threads", 1, pe.cntThreads, &first);
            printf("}");
            if (p)
                CloseHandle(p);
        } while (Process32Next(snap, &pe));
    }
    if (snap != INVALID_HANDLE_VALUE)
        CloseHandle(snap);
    printf("]\n");
    fflush(stdout);
}

static int probe(void)
{
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0])
            continue;
        probe_one(line);
    }
    return 0;
}

static int hold(int handles, int megabytes)
{
    for (int i = 0; i < handles; i++)
        CreateEventW(NULL, FALSE, FALSE, NULL);
    SIZE_T bytes = (SIZE_T)megabytes << 20;
    if (bytes) {
        char *m = VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (m)
            for (SIZE_T i = 0; i < bytes; i += 4096)
                m[i] = 1;
    }
    printf("held %lu\n", GetCurrentProcessId());
    fflush(stdout);
    char line[64];
    fgets(line, sizeof line, stdin);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "bridge"))
        return bridge(argv[2], atoi(argv[3]));
    if (argc == 2 && !strcmp(argv[1], "probe"))
        return probe();
    if (argc == 4 && !strcmp(argv[1], "hold"))
        return hold(atoi(argv[2]), atoi(argv[3]));
    fprintf(stderr, "usage: wine_helper.exe bridge <pipe name> <port> | probe | hold <handles> <MB>\n");
    return 2;
}
