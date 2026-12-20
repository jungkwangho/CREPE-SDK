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
 *
 * With CREPE_CALL_TASK (the simulator build) a CALL runs on a thread of its
 * own, as on ESP-IDF and Zephyr boards (docs/protocol.md 5.20): watches
 * and %repeat go on during a long call.
 *
 * With CREPE_NET (tools/build_host.py sim --key FILE) it also takes
 * authenticated connections as a network board does (docs/protocol.md 12):
 *   --net-port N   printed as "crepe-sim network on 127.0.0.1:N"
 * The plain port stays the "serial" link.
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

#ifdef _WIN32
#define _CRT_RAND_S /* rand_s: the RNG of crepe_port_random */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crepe.h"
#include "crepe_host.h"
#if CREPE_NET
#include "crepe_net.h"
#endif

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

#if CREPE_CALL_TASK
/* ---- calls on a thread of their own ------------------------------------
 * Two locks, both recursive: whole frames out (crepe_frame.c TX_LOCK; a
 * failed send drops the client inside it) and the IRQ_SAVE stand-in
 * (traces and the send queue from both threads). */
#ifdef _WIN32
static CRITICAL_SECTION tx_cs, irq_cs;
static HANDLE call_ev, done_ev;
static DWORD call_tid;
void crepe_tx_lock(void) { EnterCriticalSection(&tx_cs); }
void crepe_tx_unlock(void) { LeaveCriticalSection(&tx_cs); }
void crepe_host_lock(void) { EnterCriticalSection(&irq_cs); }
void crepe_host_unlock(void) { LeaveCriticalSection(&irq_cs); }
static int call_kicked;
void crepe_port_call_kick(void)
{
    ResetEvent(done_ev); /* a stale "done" from a long call */
    call_kicked = 1;
    SetEvent(call_ev);
}
void crepe_port_call_done(void) { SetEvent(done_ev); }
/* after crepe_poll(): a short call's answer at once (review A-M1) */
static void call_wait_short(void)
{
    if (call_kicked) {
        call_kicked = 0;
        if (WaitForSingleObject(done_ev, 5) == WAIT_OBJECT_0)
            crepe_poll();
    }
}
uint8_t crepe_port_in_call_task(void) { return GetCurrentThreadId() == call_tid; }
static DWORD WINAPI call_main(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(call_ev, INFINITE);
        crepe_call_work();
    }
}
static void call_start(void)
{
    InitializeCriticalSection(&tx_cs);
    InitializeCriticalSection(&irq_cs);
    call_ev = CreateEvent(NULL, FALSE, FALSE, NULL);
    done_ev = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!call_ev || !done_ev)
        return; /* calls run on the main thread, as without it (re-check L2) */
    {
        HANDLE t = CreateThread(NULL, 0, call_main, NULL, 0, &call_tid);
        if (!t)
            return;
        CloseHandle(t);
    }
    crepe_call_async = 1;
}
#else
static pthread_mutex_t tx_mx, irq_mx, call_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t call_cv = PTHREAD_COND_INITIALIZER, done_cv = PTHREAD_COND_INITIALIZER;
static int call_kicked, call_finished, poll_kicked;
static pthread_t call_th;
void crepe_tx_lock(void) { pthread_mutex_lock(&tx_mx); }
void crepe_tx_unlock(void) { pthread_mutex_unlock(&tx_mx); }
void crepe_host_lock(void) { pthread_mutex_lock(&irq_mx); }
void crepe_host_unlock(void) { pthread_mutex_unlock(&irq_mx); }
void crepe_port_call_kick(void)
{
    pthread_mutex_lock(&call_mx);
    call_kicked = 1;
    call_finished = 0;
    poll_kicked = 1;
    pthread_cond_signal(&call_cv);
    pthread_mutex_unlock(&call_mx);
}
void crepe_port_call_done(void)
{
    pthread_mutex_lock(&call_mx);
    call_finished = 1;
    pthread_cond_signal(&done_cv);
    pthread_mutex_unlock(&call_mx);
}
/* after crepe_poll(): a short call's answer at once (review A-M1) */
static void call_wait_short(void)
{
    struct timespec t;
    int done;
    if (!poll_kicked)
        return;
    poll_kicked = 0;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += 5000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&call_mx);
    while (!call_finished && pthread_cond_timedwait(&done_cv, &call_mx, &t) == 0) {
    }
    done = call_finished;
    pthread_mutex_unlock(&call_mx);
    if (done)
        crepe_poll();
}
uint8_t crepe_port_in_call_task(void) { return pthread_equal(pthread_self(), call_th) != 0; }
static void *call_main(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&call_mx);
        while (!call_kicked)
            pthread_cond_wait(&call_cv, &call_mx);
        call_kicked = 0;
        pthread_mutex_unlock(&call_mx);
        crepe_call_work();
    }
    return NULL;
}
static void call_start(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&tx_mx, &a);
    pthread_mutex_init(&irq_mx, &a);
    if (pthread_create(&call_th, NULL, call_main, NULL) == 0) {
        pthread_detach(call_th);
        crepe_call_async = 1;
    }
}
#endif
#define TX_LOCK_() crepe_tx_lock()
#define TX_UNLOCK_() crepe_tx_unlock()
#else
#define TX_LOCK_() ((void)0)
#define TX_UNLOCK_() ((void)0)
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

/* why: what ended it (the tests print the sim's log when a link drops) */
static void drop_client(const char *why, int err)
{
    if (csock != BAD_SOCK) {
        closesock(csock);
        csock = BAD_SOCK;
        printf("[sim] client disconnected (%s %d)\n", why, err);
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
    {
#ifdef _WIN32
        int e = rxn < 0 ? WSAGetLastError() : 0;
#else
        int e = rxn < 0 ? errno : 0;
#endif
        TX_LOCK_(); /* the call thread may be sending */
        drop_client(rxn == 0 ? "recv end" : "recv error", e); /* 0 = orderly close */
        TX_UNLOCK_();
    }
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
#ifdef _WIN32
        drop_client("send error", WSAGetLastError());
#else
        drop_client("send error", errno);
#endif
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
    TX_LOCK_(); /* not inside a frame the other thread sends */
    while (*s) crepe_port_putc((uint8_t)*s++);
    crepe_port_flush();
    TX_UNLOCK_();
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

#if CREPE_NET
/* ---- the network link (protocol.md 12) ---------------------------------- */
static sock_t nsock = BAD_SOCK;             /* its listener */
static sock_t ns[CREPE_NET_SLOTS] = {BAD_SOCK, BAD_SOCK};
static uint8_t nbuf[CREPE_NET_SLOTS][1024]; /* read, not yet taken */
static int nn[CREPE_NET_SLOTS];

int crepe_port_net_send(int s, const uint8_t *p, size_t n)
{
    size_t off = 0;
    uint64_t until = crepe_host_micros64() + 500000u; /* ~500 ms, by the clock */
    while (ns[s] != BAD_SOCK && off < n) {
        int k = (int)send(ns[s], (const char *)p + off, (int)(n - off), 0);
        if (k > 0) {
            off += (size_t)k;
            continue;
        }
        /* a peer that stops reading: given up after ~500 ms (crepe_net.h) */
#ifdef _WIN32
        if (WSAGetLastError() == WSAEWOULDBLOCK && crepe_host_micros64() < until) { Sleep(1); continue; }
#else
        if ((errno == EAGAIN || errno == EWOULDBLOCK) && crepe_host_micros64() < until) {
            struct timespec ms = {0, 1000000L};
            nanosleep(&ms, NULL);
            continue;
        }
#endif
        return -1;
    }
    return ns[s] == BAD_SOCK ? -1 : 0;
}

void crepe_port_net_close(int s)
{
    if (ns[s] != BAD_SOCK) {
        closesock(ns[s]);
        ns[s] = BAD_SOCK;
        printf("[sim] network connection %d closed\n", s);
        fflush(stdout);
    }
    nn[s] = 0;
}

void crepe_port_random(uint8_t *p, size_t n)
{
#ifdef _WIN32
    while (n) {
        unsigned v;
        int k;
        rand_s(&v);
        for (k = 0; k < 4 && n; k++, n--)
            *p++ = (uint8_t)(v >> (8 * k));
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(p, 1, n, f) != n) {
        fprintf(stderr, "crepe-sim: no /dev/urandom\n");
        exit(1);
    }
    fclose(f);
#endif
}

void crepe_port_net_poll(void)
{
    int s;
    if (nsock == BAD_SOCK)
        return;
    {
        sock_t c = accept(nsock, NULL, NULL);
        if (c != BAD_SOCK) {
            int one = 1;
            set_nonblock(c);
            setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
            s = crepe_net_accept();
            if (s < 0) {
                closesock(c); /* another is authenticating: refused */
            } else {
                ns[s] = c; /* the slot's socket, then its CHALLENGE */
                nn[s] = 0;
                printf("[sim] network connection %d\n", s);
                fflush(stdout);
                crepe_net_open(s);
            }
        }
    }
    for (s = 0; s < CREPE_NET_SLOTS; s++) {
        int k, took;
        if (ns[s] == BAD_SOCK)
            continue;
        if (nn[s] < (int)sizeof nbuf[s]) {
            k = (int)recv(ns[s], (char *)nbuf[s] + nn[s], (int)sizeof nbuf[s] - nn[s], 0);
            if (k == 0) {
                crepe_net_gone(s);
                crepe_port_net_close(s);
                continue;
            }
            if (k < 0) {
#ifdef _WIN32
                if (WSAGetLastError() != WSAEWOULDBLOCK) {
#else
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
#endif
                    crepe_net_gone(s);
                    crepe_port_net_close(s);
                    continue;
                }
                k = 0;
            }
            nn[s] += k;
        }
        if (!nn[s])
            continue;
        took = crepe_net_rx(s, nbuf[s], (size_t)nn[s]);
        if (took < 0) {
            crepe_port_net_close(s); /* closed already if it sent a CLOSE */
            continue;
        }
        memmove(nbuf[s], nbuf[s] + took, (size_t)(nn[s] - took));
        nn[s] -= took;
    }
}

/* RESET: the program starts over (a board's restart): the connections go,
 * the runtime's state with them. */
void crepe_port_restart(void)
{
    int s;
    printf("[sim] restart\n");
    fflush(stdout);
    for (s = 0; s < CREPE_NET_SLOTS; s++) {
        crepe_net_gone(s);
        if (ns[s] != BAD_SOCK)
            shutdown(ns[s], 1); /* the RET was sent: a graceful end, not a reset */
        crepe_port_net_close(s);
    }
    TX_LOCK_();
    drop_client("restart", 0);
    TX_UNLOCK_();
    crepe_init();
}

static int net_pending(void)
{
    int s;
    for (s = 0; s < CREPE_NET_SLOTS; s++)
        if (nn[s])
            return 1;
    return 0;
}
#endif

static void wait_io(void)
{
    fd_set rd;
    struct timeval tv;
    sock_t s = (csock != BAD_SOCK) ? csock : lsock, top = s;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
#if CREPE_NET
    {
        int i;
        if (net_pending())
            return; /* bytes read, not yet taken */
        if (nsock != BAD_SOCK) {
            FD_SET(nsock, &rd);
            if (nsock > top) top = nsock;
        }
        for (i = 0; i < CREPE_NET_SLOTS; i++)
            if (ns[i] != BAD_SOCK) {
                FD_SET(ns[i], &rd);
                if (ns[i] > top) top = ns[i];
            }
    }
#endif
    tv.tv_sec = 0;
    tv.tv_usec = 2000;
    select((int)top + 1, &rd, NULL, NULL, &tv);
}

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    int port = 5555, i, one = 1;
#if CREPE_NET
    int net_port = -1;
#endif

    for (i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--port"))
            port = atoi(argv[++i]);
#if CREPE_NET
        else if (!strcmp(argv[i], "--net-port"))
            net_port = atoi(argv[++i]);
#endif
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
    (void)crepe_host_micros64(); /* the clock starts here, on this thread */
#if CREPE_CALL_TASK
    call_start();
#endif
    printf("crepe-sim listening on 127.0.0.1:%u\n", ntohs(a.sin_port));
#if CREPE_NET
    if (net_port >= 0) {
        struct sockaddr_in na;
        socklen_t nlen = sizeof na;
        nsock = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(nsock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
        memset(&na, 0, sizeof na);
        na.sin_family = AF_INET;
        na.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        na.sin_port = htons((uint16_t)net_port);
        if (bind(nsock, (struct sockaddr *)&na, sizeof na) != 0 || listen(nsock, 4) != 0) {
            fprintf(stderr, "crepe-sim: cannot listen on network port %d\n", net_port);
            return 1;
        }
        getsockname(nsock, (struct sockaddr *)&na, &nlen);
        set_nonblock(nsock);
        printf("crepe-sim network on 127.0.0.1:%u\n", ntohs(na.sin_port));
    }
#endif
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
#if CREPE_CALL_TASK
        call_wait_short();
#endif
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
