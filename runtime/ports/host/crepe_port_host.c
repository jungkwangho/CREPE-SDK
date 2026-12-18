/* crepe_port_host.c - host port: the runtime as a TCP server ("crepe-sim").
 *
 * Built with CREPE_PORT_HOST.  One client at a time on 127.0.0.1:<port>.
 * MEM_READ/WRITE address a virtual RAM window (crepe_host_ram) announced in
 * HELLO as 0x20000000.. (docs/protocol.md 1).
 *
 *   crepe-sim [--port N] [--parent PID]
 *                            N = 0 picks a free port; the chosen port is
 *                            printed as "crepe-sim listening on 127.0.0.1:N".
 *                            --parent: exit once process PID has gone (the
 *                            editor that started it crashed or was killed
 *                            and never stopped it), even while a called
 *                            function runs forever.
 *
 * POSIX builds link with -pthread (the --parent watcher is a thread; glibc
 * before 2.34 needs it): tools/build_host.py adds it, a build of your own
 * must too.
 */
#if defined(CREPE_PORT_HOST) && !defined(CREPE_HOST_NO_MAIN)

/* -std=c11 hides POSIX on glibc (clock_gettime, nanosleep): ask for it
 * before any header.  macOS hides the BSD types its socket headers need
 * under _POSIX_C_SOURCE unless _DARWIN_C_SOURCE is set too. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crepe.h"
#include "crepe_host.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define closesock closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define closesock close
#endif

uint8_t crepe_host_ram[CREPE_HOST_RAM_SIZE];
#if CREPE_REG
/* REG_READ / REG_WRITE: 0x40000000.. (crepe_config.h) */
uint32_t crepe_host_regs[CREPE_HOST_REG_SIZE / 4];
uint8_t crepe_host_reg_bus_error;
uint8_t crepe_host_in_isr; /* tests: crepe_log() as from an interrupt (crepe_txq.c) */
#endif

static sock_t lsock = BAD_SOCK, csock = BAD_SOCK;
static uint8_t rxb[512];
static int rxn, rxi;
static uint8_t txb[1024];
static int txn;

static void set_nonblock(sock_t s)
{
#ifdef _WIN32
    u_long one = 1;
    ioctlsocket(s, FIONBIO, &one);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

#ifdef CREPE_SIM_COVERAGE
/* Coverage builds (tools/coverage.py): the tests kill crepe-sim, so the profile
 * is written as we go - to a temporary file that then replaces
 * $CREPE_SIM_PROFILE in one step, so a kill never leaves a torn file. */
int __llvm_profile_write_file(void);
void __llvm_profile_set_filename(const char *name);
static void cov_dump(void)
{
    static char fin[600], tmp[620];
    const char *dir = getenv("CREPE_SIM_PROFILE_DIR");
    if (!dir) return;
    if (!fin[0]) {
#ifdef _WIN32
        snprintf(fin, sizeof fin, "%s/sim-%lu.profraw", dir, (unsigned long)GetCurrentProcessId());
#else
        snprintf(fin, sizeof fin, "%s/sim-%lu.profraw", dir, (unsigned long)getpid());
#endif
        snprintf(tmp, sizeof tmp, "%s.tmp", fin);
    }
    __llvm_profile_set_filename(tmp);
    if (__llvm_profile_write_file() != 0) return;
#ifdef _WIN32
    MoveFileExA(tmp, fin, MOVEFILE_REPLACE_EXISTING);
#else
    rename(tmp, fin);
#endif
}
#define COV_DUMP() cov_dump()
#else
#define COV_DUMP() ((void)0)
#endif

static void drop_client(void)
{
    if (csock != BAD_SOCK) {
        closesock(csock);
        csock = BAD_SOCK;
        printf("[sim] client disconnected\n");
        fflush(stdout);
        COV_DUMP();
    }
    rxn = rxi = 0;
    txn = 0;
}

int16_t crepe_port_getc(void)
{
    if (rxi < rxn) return rxb[rxi++];
    if (csock == BAD_SOCK) return -1;
    rxi = 0;
    rxn = (int)recv(csock, (char *)rxb, sizeof rxb, 0);
    if (rxn > 0) return rxb[rxi++];
#ifdef _WIN32
    if (rxn < 0 && WSAGetLastError() == WSAEWOULDBLOCK) { rxn = 0; return -1; }
#else
    if (rxn < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { rxn = 0; return -1; }
#endif
    drop_client();                      /* 0 = orderly close, <0 = error */
    return -1;
}

void crepe_port_putc(uint8_t b)
{
    if (txn == (int)sizeof txb) crepe_port_flush();
    txb[txn++] = b;
}

void crepe_port_flush(void)
{
    int off = 0;
    while (csock != BAD_SOCK && off < txn) {
        int k = (int)send(csock, (const char *)txb + off, txn - off, 0);
        if (k > 0) { off += k; continue; }
#ifdef _WIN32
        if (WSAGetLastError() == WSAEWOULDBLOCK) { Sleep(1); continue; }
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct timespec ms = {0, 1000000L}; /* usleep is not POSIX 2008 */
            nanosleep(&ms, NULL);
            continue;
        }
#endif
        drop_client();
        break;
    }
    txn = 0;
}

/* The simulator's one clock: µs since it started, as a board's since boot.
 * crepe_micros() and the mock HAL's millis() / micros() all read it. */
uint64_t crepe_host_micros64(void)
{
    static uint64_t base;
    static int based;
    uint64_t us;
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    /* in two parts: count * 10^6 overflows after days of uptime */
    us = (uint64_t)(c.QuadPart / f.QuadPart) * 1000000u +
         (uint64_t)(c.QuadPart % f.QuadPart) * 1000000u / (uint64_t)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    us = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
    if (!based) {
        base = us;
        based = 1;
    }
    return us - base;
}

uint32_t crepe_micros(void) { return (uint32_t)crepe_host_micros64(); }

/* Raw bytes on the same "wire", outside any frame: what Serial.print does on
 * a single-UART board.  The PC shows them as [log]. */
void crepe_host_print(const char *s)
{
    while (*s) crepe_port_putc((uint8_t)*s++);
    crepe_port_flush();
}

/* ---- --parent: end with the editor -------------------------------------
 * A thread of its own, not a signal: a signal would cut short the sleeps of
 * the user's functions and take SIGALRM from them (review #7 H2, M1). */
#ifdef _WIN32
static DWORD WINAPI watch_parent(LPVOID h)
{
    WaitForSingleObject((HANDLE)h, INFINITE);
    ExitProcess(0); /* does not return */
}

static void exit_with_parent(long pid)
{
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) {
        DWORD e = GetLastError();
        if (e == ERROR_INVALID_PARAMETER)
            exit(0); /* gone already */
        fprintf(stderr, "crepe-sim: cannot watch process %ld (error %lu)\n", pid, (unsigned long)e);
        exit(2);
    }
    CloseHandle(CreateThread(NULL, 0, watch_parent, h, 0, NULL));
}
#else
static pid_t parent_pid;
static int parent_is_ours; /* started by it: getppid() tells, pid reuse aside */

static void *watch_parent(void *arg)
{
    struct timespec s = {1, 0};
    (void)arg;
    for (;;) {
        nanosleep(&s, NULL);
        if (parent_is_ours ? getppid() != parent_pid : (kill(parent_pid, 0) != 0 && errno == ESRCH))
            _exit(0);
    }
    return NULL;
}

static void exit_with_parent(long pid)
{
    pthread_t t;
    parent_pid = (pid_t)pid;
    parent_is_ours = getppid() == parent_pid;
    if (!parent_is_ours && kill(parent_pid, 0) != 0 && errno == ESRCH)
        exit(0); /* gone already */
    if (pthread_create(&t, NULL, watch_parent, NULL) == 0)
        pthread_detach(t);
}
#endif

static void wait_io(void)
{
    fd_set rd;
    struct timeval tv;
    sock_t s = (csock != BAD_SOCK) ? csock : lsock;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    tv.tv_sec = 0;
    tv.tv_usec = 2000;
    select((int)s + 1, &rd, NULL, NULL, &tv);
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    int port = 5555, i, one = 1;

    for (i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--port"))
            port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--parent")) {
            long pid = atol(argv[++i]);
            if (pid <= 0) { /* kill(0, 0) is the process group: never gone */
                fprintf(stderr, "crepe-sim: --parent needs a process id, not '%s'\n", argv[i]);
                return 2;
            }
            exit_with_parent(pid);
        }
    }

#ifdef _WIN32
    {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
    }
#endif
    lsock = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    if (bind(lsock, (struct sockaddr *)&a, sizeof a) != 0 || listen(lsock, 1) != 0) {
        fprintf(stderr, "crepe-sim: cannot listen on port %d\n", port);
        return 1;
    }
    getsockname(lsock, (struct sockaddr *)&a, &alen);
    set_nonblock(lsock);
    printf("crepe-sim listening on 127.0.0.1:%u\n", ntohs(a.sin_port));
    fflush(stdout);

    for (;;) {
        if (csock == BAD_SOCK) {
            sock_t c = accept(lsock, NULL, NULL);
            if (c != BAD_SOCK) {
                csock = c;
                set_nonblock(csock);
                setsockopt(csock, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
                printf("[sim] client connected\n");
                fflush(stdout);
            }
        }
        crepe_poll();
        if (rxi >= rxn) wait_io();
#ifdef CREPE_SIM_COVERAGE
        {   /* once a second: a write stalls the loop, and timed tests
             * (%repeat, sampling) read the gaps as a slow board */
            static uint64_t last;
            uint64_t now = crepe_host_micros64();
            if (now - last >= 1000000u) {
                last = now;
                COV_DUMP();
            }
        }
#endif
    }
}

#endif
