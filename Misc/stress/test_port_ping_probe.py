"""Exercise port ping probe concurrency, protocol detection, challenge/cooldown contamination
protection, backoff intervals, disconnect races, worker ownership, local send failure bounds,
Windows IPv4/IPv6 bind leaks, live-socket Mode 1 baseline with frame-polling uncertainty,
and Mode 1 reliable finalist selection.

Run with: python Misc/stress/test_port_ping_probe.py
"""

from pathlib import Path
import math
import os
import random
import shlex
import shutil
import socket
import socketserver
import struct
import subprocess
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
dgrm_src = (ROOT / "Quake/net_dgrm.c").read_text(encoding="utf-8")
common_src = (ROOT / "Quake/common.c").read_text(encoding="utf-8")
main_src = (ROOT / "Quake/net_main.c").read_text(encoding="utf-8")
wins_src = (ROOT / "Quake/net_wins.c").read_text(encoding="utf-8")


def extract_block(text, start_marker, end_marker):
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    return text[start:end]


q_strcasecmp_src = extract_block(common_src, "int q_strcasecmp(", "\n}\n") + "\n}\n"

net_pktloss_src = extract_block(
    main_src,
    "int NET_QSocketGetPacketLoss(const qsocket_t *s)",
    "double NET_QSocketGetTime",
)
net_sustained_loss_src = extract_block(
    main_src,
    "qboolean NET_QSocketHasSustainedPacketLoss(",
    "void *NET_QSocketGetReadEvent",
)

probe_cvars_src = extract_block(
    dgrm_src,
    "cvar_t cl_portpingprobe_enable =",
    "cvar_t net_masters[] =",
)
probe_impl_src = extract_block(
    dgrm_src,
    "#define PORTPINGPROBE_FINALISTS 8",
    "#ifdef BAN_TEST",
)

HARNESS_HEADER = r'''
#include "quakedef.h"
#include "arch_def.h"
#include "net_sys.h"
#include "net_defs.h"
#include "q_ctype.h"
#ifdef _WIN32
#include "wsaerror.h"
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int net_hostport = 26000, DEFAULTnet_hostport = 26000;
cvar_t developer = {"developer", "1"};
client_static_t cls;
static int myDriverLevel = 1;

static int network_biglong(int value) { return (int)htonl((unsigned int)value); }
int (*BigLong)(int) = network_biglong;

double Sys_DoubleTime(void) {
    return SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
}

void Sys_Sleep(unsigned long msecs) {
    SDL_Delay(msecs);
}

void *Z_Malloc(int size) {
    void *p = calloc(1, (size_t)size);
    assert(p != NULL);
    return p;
}

void Z_Free(void *ptr) {
    free(ptr);
}

void Q_memset(void *dest, int fill, size_t count) {
    memset(dest, fill, count);
}

int q_snprintf(char *str, size_t size, const char *format, ...) {
    va_list args;
    int ret;
    va_start(args, format);
    ret = vsnprintf(str, size, format, args);
    va_end(args);
    return ret;
}

char *va(const char *format, ...) {
    static char bufs[4][1024];
    static int idx = 0;
    char *buf = bufs[idx++ & 3];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, 1024, format, args);
    va_end(args);
    return buf;
}

static char last_cbuf[1024];
static int cbuf_add_count = 0;
void Cbuf_AddText(const char *text) {
    q_strlcpy(last_cbuf, text, sizeof(last_cbuf));
    cbuf_add_count++;
}

static char last_con_line[1024];
static void (*thread_capture_fn)(void *, const char *, qboolean) = NULL;
static void *thread_capture_data = NULL;
static SDL_Mutex *capture_mutex = NULL;

void Con_SetThreadPrintCapture(void (*fn)(void *, const char *, qboolean), void *data) {
    SDL_LockMutex(capture_mutex);
    thread_capture_fn = fn;
    thread_capture_data = data;
    SDL_UnlockMutex(capture_mutex);
}

static void test_emit_print(const char *buf, qboolean dev_only) {
    SDL_LockMutex(capture_mutex);
    if (thread_capture_fn) {
        thread_capture_fn(thread_capture_data, buf, dev_only);
        SDL_UnlockMutex(capture_mutex);
        return;
    }
    SDL_UnlockMutex(capture_mutex);
    if (!dev_only)
        q_strlcpy(last_con_line, buf, sizeof(last_con_line));
}

void Con_Printf(const char *fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    test_emit_print(buf, false);
}

void Con_SafePrintf(const char *fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    test_emit_print(buf, false);
}

void Con_DPrintf(const char *fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    test_emit_print(buf, true);
}

void Con_AddToTabList(const char *name, const char *partial, const char *type, const char *extra) {
    (void)name; (void)partial; (void)type; (void)extra;
}

void Cvar_SetValueQuick(cvar_t *var, float value) {
    var->value = value;
}

const char *NET_QSocketGetOwnerString(const struct qsocket_s *sock) { (void)sock; return "test"; }
unsigned int NET_QSocketGetUnreliableReceiveMapDrops(const struct qsocket_s *sock) { (void)sock; return 0; }
unsigned int NET_QSocketGetUnreliableReceiveTotalDrops(const struct qsocket_s *sock) { (void)sock; return 0; }

qboolean NET_HostnameCache_FormatDetailedDisplay(const char *address, int default_port, char *out, size_t outsize) {
    (void)default_port;
    q_strlcpy(out, address ? address : "", outsize);
    return true;
}

static SDL_AtomicInt open_socket_count = {0};
static SDL_AtomicInt probe_open_calls = {0};
static SDL_AtomicInt simulated_bind_fails = {0};
static SDL_AtomicInt simulated_write_zero_calls = {0};
static int fail_bind_mod = 0;
static int force_write_zero_after = -1;
static SDL_AtomicInt total_write_calls = {0};
static int test_dualstack_v4_port = 0;
static int test_dualstack_v6_port = 0;

static sys_socket_t test_open_udp_internal(int family, int port) {
    sys_socket_t s;
    if (port > 0 && fail_bind_mod > 0 && (port % fail_bind_mod) == 0) {
        SDL_AddAtomicInt(&simulated_bind_fails, 1);
        return INVALID_SOCKET;
    }
    s = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return INVALID_SOCKET;
#ifdef _WIN32
    {
        u_long nb = 1;
        BOOL connreset = FALSE;
        DWORD bytes = 0;
        if (ioctlsocket(s, FIONBIO, &nb) == SOCKET_ERROR) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &connreset, sizeof(connreset), NULL, 0, &bytes, NULL, NULL);
    }
#else
    {
        int nb = 1;
        if (ioctl(s, FIONBIO, &nb) == -1) {
            close(s);
            return INVALID_SOCKET;
        }
    }
#endif
    if (family == AF_INET) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((unsigned short)port);
        if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    } else {
        struct sockaddr_in6 addr6;
        memset(&addr6, 0, sizeof(addr6));
        addr6.sin6_family = AF_INET6;
        addr6.sin6_addr = in6addr_loopback;
        addr6.sin6_port = htons((unsigned short)port);
        if (bind(s, (struct sockaddr *)&addr6, sizeof(addr6)) != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }
    SDL_AddAtomicInt(&open_socket_count, 1);
    return s;
}

static sys_socket_t test_open4(int port) { return test_open_udp_internal(AF_INET, port); }
static sys_socket_t test_open4_probe(int port) {
    SDL_AddAtomicInt(&probe_open_calls, 1);
    return test_open_udp_internal(AF_INET, port);
}
static sys_socket_t test_open6(int port) { return test_open_udp_internal(AF_INET6, port); }
static sys_socket_t test_open6_probe(int port) {
    SDL_AddAtomicInt(&probe_open_calls, 1);
    return test_open_udp_internal(AF_INET6, port);
}

static int test_close(sys_socket_t s) {
    SDL_AddAtomicInt(&open_socket_count, -1);
    return closesocket(s);
}

static int test_read(sys_socket_t s, byte *buf, int len, struct qsockaddr *addr) {
    socklen_t alen = sizeof(*addr);
    int r = recvfrom(s, (char *)buf, len, 0, (struct sockaddr *)addr, &alen);
    if (r == SOCKET_ERROR) {
        int err = SOCKETERRNO;
#ifdef _WIN32
        if (err == WSAEWOULDBLOCK || err == WSAECONNRESET) return 0;
#else
        if (err == EWOULDBLOCK || err == EAGAIN || err == ECONNREFUSED) return 0;
#endif
        return -1;
    }
    return r;
}

static int test_write(sys_socket_t s, byte *buf, int len, struct qsockaddr *addr) {
    int n = SDL_AddAtomicInt(&total_write_calls, 1);
    if (force_write_zero_after >= 0 && n >= force_write_zero_after) {
        SDL_AddAtomicInt(&simulated_write_zero_calls, 1);
        return 0;
    }
    socklen_t alen = (addr->qsa_family == AF_INET6)
        ? (socklen_t)sizeof(struct sockaddr_in6)
        : (socklen_t)sizeof(struct sockaddr_in);
    return sendto(s, (const char *)buf, len, 0, (const struct sockaddr *)addr, alen);
}

static const char *test_addr_to_string(struct qsockaddr *addr, qboolean masked) {
    static char buf[128];
    (void)masked;
    if (addr->qsa_family == AF_INET6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)addr;
        q_snprintf(buf, sizeof(buf), "[::1]:%u", (unsigned)ntohs(a->sin6_port));
    } else {
        struct sockaddr_in *a = (struct sockaddr_in *)addr;
        q_snprintf(buf, sizeof(buf), "127.0.0.1:%u", (unsigned)ntohs(a->sin_port));
    }
    return buf;
}

static int test_get_sock_addr(sys_socket_t s, struct qsockaddr *addr) {
    socklen_t alen = sizeof(*addr);
    memset(addr, 0, sizeof(*addr));
    return getsockname(s, (struct sockaddr *)addr, &alen);
}

static int test_get_addr4(const char *name, struct qsockaddr *addr) {
    net_endpoint_t ep;
    int port;
    if (!strcmp(name, "dualstack.test:26000")) {
        if (test_dualstack_v4_port <= 0) return -1;
        port = test_dualstack_v4_port;
    } else if (NET_ParseEndpoint(name, net_hostport, &ep) && ep.kind == NET_HOST_IPV4) {
        port = ep.port;
    } else {
        return -1;
    }
    memset(addr, 0, sizeof(*addr));
    addr->qsa_family = AF_INET;
    ((struct sockaddr_in *)addr)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ((struct sockaddr_in *)addr)->sin_port = htons((unsigned short)port);
    return 0;
}

static int test_get_addr6(const char *name, struct qsockaddr *addr) {
    net_endpoint_t ep;
    int port;
    if (!strcmp(name, "dualstack.test:26000")) {
        if (test_dualstack_v6_port <= 0) return -1;
        port = test_dualstack_v6_port;
    } else if (NET_ParseEndpoint(name, net_hostport, &ep) && ep.kind == NET_HOST_IPV6) {
        port = ep.port;
    } else {
        return -1;
    }
    memset(addr, 0, sizeof(*addr));
    addr->qsa_family = AF_INET6;
    ((struct sockaddr_in6 *)addr)->sin6_addr = in6addr_loopback;
    ((struct sockaddr_in6 *)addr)->sin6_port = htons((unsigned short)port);
    return 0;
}

static int test_addr_compare(struct qsockaddr *a1, struct qsockaddr *a2) {
    if (a1->qsa_family != a2->qsa_family) return -1;
    if (a1->qsa_family == AF_INET6) {
        struct sockaddr_in6 *x = (struct sockaddr_in6 *)a1;
        struct sockaddr_in6 *y = (struct sockaddr_in6 *)a2;
        if (memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) != 0) return -1;
        return x->sin6_port == y->sin6_port ? 0 : 1;
    } else {
        struct sockaddr_in *x = (struct sockaddr_in *)a1;
        struct sockaddr_in *y = (struct sockaddr_in *)a2;
        if (x->sin_addr.s_addr != y->sin_addr.s_addr) return -1;
        return x->sin_port == y->sin_port ? 0 : 1;
    }
}

static int test_get_port(struct qsockaddr *addr) {
    if (addr->qsa_family == AF_INET6)
        return ntohs(((struct sockaddr_in6 *)addr)->sin6_port);
    return ntohs(((struct sockaddr_in *)addr)->sin_port);
}

net_landriver_t net_landrivers[] = {
    {
        "Winsock TCPIP", true, 0, NET_HOST_IPV4,
        NULL, NULL, NULL, NULL,
        test_open4, test_open4_probe, test_close, NULL, NULL,
        test_read, test_write, NULL,
        test_addr_to_string, NULL, test_get_sock_addr, NULL,
        test_get_addr4, test_addr_compare, test_get_port, NULL, INVALID_SOCKET
    },
    {
        "Winsock IPv6", true, 0, NET_HOST_IPV6,
        NULL, NULL, NULL, NULL,
        test_open6, test_open6_probe, test_close, NULL, NULL,
        test_read, test_write, NULL,
        test_addr_to_string, NULL, test_get_sock_addr, NULL,
        test_get_addr6, test_addr_compare, test_get_port, NULL, INVALID_SOCKET
    }
};
const int net_numlandrivers = 2;
'''

TEST_MAIN = r'''
static void poll_live_socket(qsocket_t *sock) {
    byte buf[2048];
    struct qsockaddr from;
    int r;
    if (!sock || sock->socket == INVALID_SOCKET)
        return;
    while ((r = test_read(sock->socket, buf, sizeof(buf), &from)) > 0) {
        (void)NET_PortPingProbe_TryConsumePairedLiveReply(sock, &from, buf, r);
    }
}

static void run_probe_until_done(const char *addr, qboolean background, double max_wait) {
    double t0 = Sys_DoubleTime();
    assert(NET_PortPingProbe_Start(addr, background));
    while (portpingprobe_ctx != NULL) {
        NET_PortPingProbe_Frame();
        if (portpingprobe_ctx == NULL)
            break;
        assert(Sys_DoubleTime() - t0 < max_wait);
        SDL_Delay(5);
    }
}

static void run_mode1_with_frame_ms(const char *addr, qsocket_t *live_sock, unsigned long frame_ms, double max_wait) {
    double t0 = Sys_DoubleTime();
    assert(NET_PortPingProbe_Start(addr, true));
    while (portpingprobe_ctx != NULL) {
        if (NET_PortPingProbe_IsPairing()) {
            poll_live_socket(live_sock);
            NET_PortPingProbe_PollPairing();
            if (portpingprobe_ctx == NULL)
                break;
            assert(Sys_DoubleTime() - t0 < max_wait);
            SDL_Delay(1);
            continue;
        }
        NET_PortPingProbe_Frame();
        if (portpingprobe_ctx == NULL)
            break;
        poll_live_socket(live_sock);
        assert(Sys_DoubleTime() - t0 < max_wait);
        SDL_Delay(frame_ms);
    }
}

static void wait_worker_done_without_frame(double max_wait) {
    double t0 = Sys_DoubleTime();
    while (SDL_GetAtomicInt(&portpingprobe_worker_running)) {
        assert(Sys_DoubleTime() - t0 < max_wait);
        SDL_Delay(5);
    }
}

static void set_paired_samples(portpingprobe_paired_t *p, const double *live, const double *cand, int count) {
    memset(p, 0, sizeof(*p));
    p->active = true;
    p->pair_index = PORTPINGPROBE_PAIRED_PROBES;
    p->live_replies = count;
    p->cand_replies = count;
    p->both_count = count;
    for (int i = 0; i < count; i++) {
        p->live_samples[i] = live[i];
        p->cand_samples[i] = cand[i];
        p->diff_samples[i] = live[i] - cand[i];
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(argc == 16);
    const char *ecmp_addr = argv[1];
    const char *nq_only_addr = argv[2];
    const char *blackout_addr = argv[3];
    const char *confirm_drop_addr = argv[4];
    test_dualstack_v4_port = atoi(argv[5]);
    test_dualstack_v6_port = atoi(argv[6]);
    const char *late_getinfo_addr = argv[7];
    const char *late_nq_addr = argv[8];
    const char *backoff_addr = argv[9];
    const char *challenge_req_addr = argv[10];
    const char *tick50_same_addr = argv[11];
    const char *tick50_jitter_loss_addr = argv[12];
    const char *tick50_faster8_addr = argv[13];
    const char *fallback_finalist_m1_addr = argv[14];
    const char *fallback_finalist_m2_addr = argv[15];

#ifdef _WIN32
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
    assert(SDL_Init(0));
    capture_mutex = SDL_CreateMutex();
    assert(capture_mutex != NULL);

    /* 1. Concurrent discovery + ECMP accuracy + preserved finalist socket + handoff drain + bind replacement */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 160;
    cl_portpingprobe_port_probes.value = 5;
    cl_portpingprobe_delay.value = 0;
    fail_bind_mod = 5;
    cbuf_add_count = 0;

    double t0 = Sys_DoubleTime();
    run_probe_until_done(ecmp_addr, false, 15.0);
    double ecmp_elapsed = Sys_DoubleTime() - t0;

    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_ctx == NULL);
    assert(portpingprobe_result.valid);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.best_port > 0);
    assert((portpingprobe_result.best_port % 8) == 0);
    assert(portpingprobe_result.best_replies == 5);
    assert(portpingprobe_result.has_socket);
    assert(portpingprobe_result.best_socket != INVALID_SOCKET);
    assert(SDL_GetAtomicInt(&probe_open_calls) > 160);
    assert(SDL_GetAtomicInt(&simulated_bind_fails) > 0);
    assert(ecmp_elapsed < 5.0);

    int expected_port = portpingprobe_result.best_port;
    double expected_rtt_ms = portpingprobe_result.best_rtt * 1000.0;
    assert(expected_rtt_ms > 5.0 && expected_rtt_ms < 35.0);
    assert(NET_PortPingProbe_ConsumeCompleted(ecmp_addr));

    /* Verify TakePendingSocket drains stray queued packets before handoff. */
    {
        struct qsockaddr dst;
        memset(&dst, 0, sizeof(dst));
        dst.qsa_family = AF_INET;
        ((struct sockaddr_in *)&dst)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ((struct sockaddr_in *)&dst)->sin_port = htons((unsigned short)expected_port);
        sys_socket_t sender = test_open4(0);
        assert(sender != INVALID_SOCKET);
        byte stray[] = "stray-packet";
        assert(test_write(sender, stray, sizeof(stray), &dst) == (int)sizeof(stray));
        test_close(sender);
        SDL_Delay(10);
    }

    int handed_port = 0;
    sys_socket_t handed_sock = NET_PortPingProbe_TakePendingSocket(0, &handed_port);
    assert(handed_sock != INVALID_SOCKET);
    assert(handed_port == expected_port);
    {
        byte checkbuf[64];
        struct qsockaddr from;
        assert(test_read(handed_sock, checkbuf, sizeof(checkbuf), &from) == 0);
    }
    struct qsockaddr bound_addr;
    assert(test_get_sock_addr(handed_sock, &bound_addr) == 0);
    assert(test_get_port(&bound_addr) == expected_port);
    test_close(handed_sock);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    fail_bind_mod = 0;
    printf("PASS 1: ECMP concurrent discovery + handoff drain (160 ports in %.2fs, port %d, RTT %.1fms, 0 leaks)\n",
           ecmp_elapsed, expected_port, expected_rtt_ms);

    /* 2. Staggered pure-NetQuake protocol detection */
    cl_portpingprobe_probes.value = 30;
    cl_portpingprobe_port_probes.value = 3;
    t0 = Sys_DoubleTime();
    run_probe_until_done(nq_only_addr, false, 5.0);
    double nq_elapsed = Sys_DoubleTime() - t0;
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.best_port > 0);
    assert(nq_elapsed < 1.2);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 2: Staggered NQ-only protocol detection (30 ports in %.2fs)\n", nq_elapsed);

    /* 3. Parallel dual-stack endpoint detection */
    cl_portpingprobe_probes.value = 25;
    cl_portpingprobe_port_probes.value = 3;
    t0 = Sys_DoubleTime();
    run_probe_until_done("dualstack.test:26000", false, 5.0);
    double ds_elapsed = Sys_DoubleTime() - t0;
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.landriver == 0);
    assert(portpingprobe_result.best_port > 0);
    assert(ds_elapsed < 2.2);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 3: Parallel dual-stack detection (dead IPv6 + live IPv4 in %.2fs)\n", ds_elapsed);

    /* 4. Consecutive-timeout cutoff under mid-probe blackout */
    cl_portpingprobe_probes.value = 300;
    cl_portpingprobe_port_probes.value = 3;
    t0 = Sys_DoubleTime();
    run_probe_until_done(blackout_addr, false, 8.0);
    double bo_elapsed = Sys_DoubleTime() - t0;
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.best_port == 0);
    assert(bo_elapsed < 5.0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 4: Consecutive-timeout cutoff + confirmation elimination (300-probe blackout in %.2fs)\n", bo_elapsed);

    /* 5. Confirmation early elimination */
    cl_portpingprobe_probes.value = 48;
    cl_portpingprobe_port_probes.value = 5;
    t0 = Sys_DoubleTime();
    run_probe_until_done(confirm_drop_addr, false, 8.0);
    double ce_elapsed = Sys_DoubleTime() - t0;
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.best_port > 0);
    assert((portpingprobe_result.best_port % 16) != 1);
    assert(portpingprobe_result.best_replies == 5);
    int reliable_port = portpingprobe_result.best_port;
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 5: Confirmation early elimination (selected reliable port %d in %.2fs)\n",
           reliable_port, ce_elapsed);

    /* 6. Mode 1 paired head-to-head decision matrix (unit test) */
    {
        portpingprobe_paired_t p;
        char reason[256];
        double live_min = 0.0, cand_min = 0.0, mean_diff = 0.0;
        qboolean loss_rec = false, try_next = false;

        /* (a) Identical routes on 50ms server tick (random phases 48-98ms, diffs ~0) -> REJECT */
        {
            const double live[] = {0.050, 0.058, 0.062, 0.067, 0.071, 0.075, 0.080, 0.084, 0.089, 0.092, 0.095, 0.098};
            const double cand[] = {0.050, 0.058, 0.062, 0.067, 0.071, 0.075, 0.080, 0.084, 0.089, 0.092, 0.095, 0.098};
            set_paired_samples(&p, live, cand, 12);
            assert(!NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(fabs(live_min - 0.050) < 0.001);
        }

        /* (b) Identical routes with +/-5ms jitter and 1 lucky +50ms server tick (mean +4.2ms!) -> MUST REJECT! */
        {
            const double live[] = {0.052, 0.057, 0.061, 0.066, 0.070, 0.074, 0.079, 0.083, 0.088, 0.092, 0.095, 0.099};
            const double cand[] = {0.056, 0.059, 0.062, 0.067, 0.070, 0.074, 0.079, 0.082, 0.087, 0.090, 0.092, 0.049};
            set_paired_samples(&p, live, cand, 12);
            assert(!NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(mean_diff > 0.003); /* raw mean exceeded 3ms, but Wilcoxon/median blocked the fluke! */
        }

        /* (c) Genuine 6ms faster route (3ms down, 0 tick straddles) -> APPROVE */
        {
            const double live[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.096, 0.098};
            const double cand[] = {0.047, 0.052, 0.057, 0.062, 0.067, 0.072, 0.077, 0.082, 0.087, 0.090, 0.093, 0.095};
            set_paired_samples(&p, live, cand, 12);
            assert(NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(!loss_rec);
        }

        /* (d) Genuine 6ms faster route with 1 server tick straddle (+53ms) -> APPROVE */
        {
            const double live[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.096, 0.098};
            const double cand[] = {0.047, 0.052, 0.057, 0.062, 0.067, 0.072, 0.077, 0.082, 0.087, 0.090, 0.093, 0.045};
            set_paired_samples(&p, live, cand, 12);
            assert(NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
        }

        /* (e) Pure uplink 10ms faster route (2 tick straddles, 0 losses) -> APPROVE */
        {
            const double live[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.096, 0.098};
            const double cand[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.046, 0.048};
            set_paired_samples(&p, live, cand, 12);
            assert(NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
        }

        /* (f) Candidate jitter regression -> REJECT and signal try_next */
        {
            const double live[] = {0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050};
            const double cand[] = {0.025, 0.045, 0.025, 0.045, 0.025, 0.045, 0.025, 0.045, 0.025, 0.045, 0.025, 0.045};
            set_paired_samples(&p, live, cand, 12);
            assert(!NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(try_next);
        }

        /* (g) Lossy candidate (9/12 replies vs 12/12 live) -> REJECT and signal try_next */
        {
            const double live[] = {0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050, 0.050};
            const double cand[] = {0.030, 0.030, 0.030, 0.030, 0.030, 0.030, 0.030, 0.030, 0.030};
            set_paired_samples(&p, live, cand, 9);
            p.live_replies = 12;
            p.cand_replies = 9;
            assert(!NET_PortPingProbeEvaluatePaired(&p, false, 0, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(try_next);
        }

        /* (h) Sustained packet loss recovery at equal RTT -> APPROVE with loss_rec */
        {
            const double live[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.096, 0.098};
            const double cand[] = {0.050, 0.055, 0.060, 0.065, 0.070, 0.075, 0.080, 0.085, 0.090, 0.093, 0.096, 0.098};
            set_paired_samples(&p, live, cand, 12);
            assert(NET_PortPingProbeEvaluatePaired(&p, true, 15, &live_min, &cand_min, &mean_diff, &loss_rec, &try_next, reason, sizeof(reason)));
            assert(loss_rec);
        }
    }
    printf("PASS 6: Mode 1 paired Wilcoxon/trimmed/jitter/loss-recovery unit matrix\n");

    /* 7. Delayed reply contamination (getinfo challenge) */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 1;
    cl_portpingprobe_port_probes.value = 5;
    cl_portpingprobe_delay.value = 0;
    run_probe_until_done(late_getinfo_addr, false, 8.0);
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.best_port == 0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 7: Delayed reply rejected by getinfo challenge (3/5 rejected)\n");

    /* 8. Delayed reply contamination (legacy NQ without challenge -> cooldown) */
    cl_portpingprobe_probes.value = 1;
    cl_portpingprobe_port_probes.value = 5;
    cl_portpingprobe_delay.value = 0;
    run_probe_until_done(late_nq_addr, false, 8.0);
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.best_port == 0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 8: Delayed reply drained by legacy NQ cooldown (3/5 rejected)\n");

    /* 9. Worker ownership: replacing an uncollected completed probe leaks ZERO sockets */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 10;
    cl_portpingprobe_port_probes.value = 3;
    assert(NET_PortPingProbe_Start(ecmp_addr, false));
    wait_worker_done_without_frame(5.0);
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_PROBING);
    assert(!portpingprobe_result.valid);
    assert(NET_PortPingProbe_Start(nq_only_addr, false));
    while (portpingprobe_ctx != NULL) {
        NET_PortPingProbe_Frame();
        SDL_Delay(5);
    }
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.valid);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 9: Replacing uncollected completed probe joins & frees old context (0 leaks)\n");

    /* 10. Disconnect after worker completion before Frame() never reconnects */
    {
        qsocket_t live_sock;
        memset(&live_sock, 0, sizeof(live_sock));
        cls.state = ca_connected;
        cls.netcon = &live_sock;
        live_sock.driver = myDriverLevel;
        live_sock.landriver = 0;
        live_sock.socket = test_open4(0);
        assert(live_sock.socket != INVALID_SOCKET);
        test_get_addr4(ecmp_addr, &live_sock.addr);

        cl_portpingprobe_enable.value = 1;
        cl_portpingprobe_probes.value = 10;
        cl_portpingprobe_port_probes.value = 3;
        cbuf_add_count = 0;

        assert(NET_PortPingProbe_Start(ecmp_addr, true));
        wait_worker_done_without_frame(5.0);
        cls.state = ca_disconnected;
        cls.netcon = NULL;
        NET_PortPingProbe_NotifyConnectionChanged();
        NET_PortPingProbe_RequestAbort();
        NET_PortPingProbe_Frame();
        assert(cbuf_add_count == 0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE);

        cls.state = ca_connected;
        cls.netcon = &live_sock;
        assert(NET_PortPingProbe_Start(ecmp_addr, true));
        wait_worker_done_without_frame(5.0);
        NET_PortPingProbe_NotifyConnectionChanged();
        NET_PortPingProbe_Frame();
        assert(cbuf_add_count == 0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE);

        /* Also verify disconnecting MID-PAIRING cancels cleanly with 0 leaks and 0 reconnects! */
        assert(NET_PortPingProbe_Start(ecmp_addr, true));
        wait_worker_done_without_frame(5.0);
        NET_PortPingProbe_Frame();
        assert(NET_PortPingProbe_IsPairing());
        cls.state = ca_disconnected;
        cls.netcon = NULL;
        NET_PortPingProbe_NotifyConnectionChanged();
        NET_PortPingProbe_PollPairing();
        assert(!NET_PortPingProbe_IsPairing());
        assert(portpingprobe_ctx == NULL);
        assert(cbuf_add_count == 0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE);

        test_close(live_sock.socket);
        cls.state = ca_disconnected;
        cls.netcon = NULL;
        assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    }
    printf("PASS 10: Disconnect / conn change after worker exit and mid-pairing never reconnects (0 leaks)\n");

    /* 11. Challenge-required getinfo server completes discovery + confirmation */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 40;
    cl_portpingprobe_port_probes.value = 3;
    cl_portpingprobe_delay.value = 0;
    run_probe_until_done(challenge_req_addr, false, 8.0);
    assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
    assert(portpingprobe_result.has_target);
    assert(portpingprobe_result.responsive_ports == 40);
    assert(portpingprobe_result.best_port > 0);
    assert(portpingprobe_result.best_replies == 3);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 11: Challenge-required getinfo server completed 40/40 discovery + 3/3 confirmation\n");

    /* 12. Persistent local send failures (Write()==0) terminate gracefully */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 40;
    cl_portpingprobe_port_probes.value = 3;
    cl_portpingprobe_delay.value = 0;

    SDL_SetAtomicInt(&total_write_calls, 0);
    SDL_SetAtomicInt(&simulated_write_zero_calls, 0);
    force_write_zero_after = 0;
    t0 = Sys_DoubleTime();
    run_probe_until_done(challenge_req_addr, false, 3.0);
    double z_detect_elapsed = Sys_DoubleTime() - t0;
    assert(z_detect_elapsed < 1.5);
    assert(SDL_GetAtomicInt(&simulated_write_zero_calls) <= 20);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);

    SDL_SetAtomicInt(&total_write_calls, 0);
    SDL_SetAtomicInt(&simulated_write_zero_calls, 0);
    force_write_zero_after = 1;
    t0 = Sys_DoubleTime();
    run_probe_until_done(challenge_req_addr, false, 3.0);
    double z_sample_elapsed = Sys_DoubleTime() - t0;
    assert(z_sample_elapsed < 1.5);
    assert(SDL_GetAtomicInt(&simulated_write_zero_calls) <= 32);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);

    SDL_SetAtomicInt(&total_write_calls, 0);
    SDL_SetAtomicInt(&simulated_write_zero_calls, 0);
    force_write_zero_after = 4;
    t0 = Sys_DoubleTime();
    run_probe_until_done(challenge_req_addr, false, 3.0);
    double z_disc_elapsed = Sys_DoubleTime() - t0;
    assert(z_disc_elapsed < 1.5);
    assert(SDL_GetAtomicInt(&simulated_write_zero_calls) <= 20);
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    force_write_zero_after = -1;
    printf("PASS 12: Persistent local Write()==0 bounded & clean (detect %.2fs, sample %.2fs, discovery %.2fs, 0 leaks)\n",
           z_detect_elapsed, z_sample_elapsed, z_disc_elapsed);

    /* 13. Backoff honors cl_portpingprobe_delay=250ms (Python verifies every send gap) */
    cl_portpingprobe_enable.value = 2;
    cl_portpingprobe_probes.value = 6;
    cl_portpingprobe_port_probes.value = 1;
    cl_portpingprobe_delay.value = 250;
    t0 = Sys_DoubleTime();
    run_probe_until_done(backoff_addr, false, 12.0);
    double backoff_elapsed = Sys_DoubleTime() - t0;
    NET_PortPingProbe_ClearResult();
    SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
    cl_portpingprobe_delay.value = 0;
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    printf("PASS 13: Backoff run completed (elapsed %.2fs, verifying individual send gaps in Python)\n", backoff_elapsed);

    /* 14. End-to-end Mode 1 on 50ms tick-quantized server (sys_ticrate 0.05) at 48ms ping:
     * (a) Identical 48ms routes (0 jitter) at 72fps -> 0 false reconnects
     * (b) Identical 48ms routes (+/-3ms jitter + 5% loss) at 72fps -> 0 false reconnects
     * (c) Genuine 8ms faster route (48ms -> 40ms) at 72fps -> RECONNECTS! */
    {
        qsocket_t live_sock;
        memset(&live_sock, 0, sizeof(live_sock));
        cls.state = ca_connected;
        cls.netcon = &live_sock;
        live_sock.driver = myDriverLevel;
        live_sock.landriver = 0;
        for (int p = 32102; p < 33000; p += 8) {
            live_sock.socket = test_open4(p);
            if (live_sock.socket != INVALID_SOCKET)
                break;
        }
        assert(live_sock.socket != INVALID_SOCKET);

        cl_portpingprobe_enable.value = 1;
        cl_portpingprobe_probes.value = 80;
        cl_portpingprobe_port_probes.value = 5;
        cl_portpingprobe_delay.value = 0;

        /* (a) Identical 48ms on 50ms tick */
        test_get_addr4(tick50_same_addr, &live_sock.addr);
        cbuf_add_count = 0;
        run_mode1_with_frame_ms(tick50_same_addr, &live_sock, 14, 20.0);
        assert(cbuf_add_count == 0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE);

        /* (b) Identical 48ms on 50ms tick with +/-3ms jitter + 5% packet loss */
        test_get_addr4(tick50_jitter_loss_addr, &live_sock.addr);
        cbuf_add_count = 0;
        run_mode1_with_frame_ms(tick50_jitter_loss_addr, &live_sock, 14, 20.0);
        assert(cbuf_add_count == 0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE);

        /* (c) Genuine 8ms faster route (48ms -> 40ms) on 50ms tick at 72fps (14ms frame!) */
        test_get_addr4(tick50_faster8_addr, &live_sock.addr);
        cbuf_add_count = 0;
        run_mode1_with_frame_ms(tick50_faster8_addr, &live_sock, 14, 20.0);
        assert(cbuf_add_count == 1);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
        assert((portpingprobe_result.best_port % 8) == 0);
        NET_PortPingProbe_ClearResult();
        SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);

        test_close(live_sock.socket);
        cls.state = ca_disconnected;
        cls.netcon = NULL;
        assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    }
    printf("PASS 14: End-to-end Mode 1 on 50ms server tick at 72fps: 0 false reconnects (clean + jitter/loss), 8ms faster switched (0 leaks)\n");

    /* 15. End-to-end Mode 1 vs Mode 2: 82ms current conn, Candidate A (12ms, 4/5) vs Candidate B (30ms, 5/5)!
     * - Mode 1 MUST skip Candidate A (4/5) and reconnect to Candidate B (30ms, 5/5), saving ~51ms!
     * - Mode 2 MUST retain 80% rule and still select Candidate A (12ms, 4/5)! */
    {
        qsocket_t live_sock;
        memset(&live_sock, 0, sizeof(live_sock));
        cls.state = ca_connected;
        cls.netcon = &live_sock;
        live_sock.driver = myDriverLevel;
        live_sock.landriver = 0;
        /* Pick an ordinary slow port (not % 16 == 0 or 1) for the live 82ms connection. */
        for (int p = 32002; p < 33000; p += 16) {
            live_sock.socket = test_open4(p);
            if (live_sock.socket != INVALID_SOCKET)
                break;
        }
        assert(live_sock.socket != INVALID_SOCKET);
        test_get_addr4(fallback_finalist_m1_addr, &live_sock.addr);

        cl_portpingprobe_enable.value = 1;
        cl_portpingprobe_probes.value = 160;
        cl_portpingprobe_port_probes.value = 5;
        cl_portpingprobe_delay.value = 0;
        cbuf_add_count = 0;

        run_mode1_with_frame_ms(fallback_finalist_m1_addr, &live_sock, 5, 20.0);
        assert(cbuf_add_count == 1); /* MUST reconnect to Candidate B! */
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
        assert(portpingprobe_result.best_port > 0);
        assert((portpingprobe_result.best_port % 16) == 0); /* Candidate B (30ms, 5/5)! */
        assert(portpingprobe_result.best_replies == 5);
        assert(portpingprobe_result.has_socket && portpingprobe_result.best_socket != INVALID_SOCKET);
        int m1_port = portpingprobe_result.best_port;
        double m1_rtt = portpingprobe_result.best_rtt * 1000.0;
        NET_PortPingProbe_ClearResult();
        SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);

        test_close(live_sock.socket);
        cls.state = ca_disconnected;
        cls.netcon = NULL;
        assert(SDL_GetAtomicInt(&open_socket_count) == 0);

        /* Verify Mode 2 still preserves 80% rule and selects faster 4/5 Candidate A (12ms)! */
        cl_portpingprobe_enable.value = 2;
        cl_portpingprobe_probes.value = 160;
        cl_portpingprobe_port_probes.value = 5;
        run_probe_until_done(fallback_finalist_m2_addr, false, 20.0);
        assert(NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED);
        assert(portpingprobe_result.best_port > 0);
        assert((portpingprobe_result.best_port % 16) == 1); /* Candidate A (12ms, 4/5)! */
        assert(portpingprobe_result.best_replies == 4);
        int m2_port = portpingprobe_result.best_port;
        double m2_rtt = portpingprobe_result.best_rtt * 1000.0;
        NET_PortPingProbe_ClearResult();
        SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
        assert(SDL_GetAtomicInt(&open_socket_count) == 0);

        printf("PASS 15: Mode 1 selected reliable 5/5 finalist B (port %d, %.1fms) instead of rejecting; Mode 2 kept 80%% rule for A (port %d, %.1fms)\n",
               m1_port, m1_rtt, m2_port, m2_rtt);
    }

    NET_PortPingProbe_Shutdown();
    assert(SDL_GetAtomicInt(&open_socket_count) == 0);
    SDL_DestroyMutex(capture_mutex);
    SDL_Quit();
    printf("ALL C PORT PING PROBE TESTS PASSED\n");
    return 0;
}
'''

SOURCE = (
    HARNESS_HEADER
    + "\n"
    + q_strcasecmp_src
    + "\n"
    + net_pktloss_src
    + "\n"
    + net_sustained_loss_src
    + "\n"
    + probe_cvars_src
    + "\n"
    + probe_impl_src
    + "\n"
    + TEST_MAIN
)

WINS_V4_OPEN_BLOCK = extract_block(
    wins_src,
    "static sys_socket_t WINIPv4_OpenSocketInternal (int port, qboolean quiet);",
    "//=============================================================================\n\nint WINS_CloseSocket",
)
WINS_V6_OPEN_BLOCK = extract_block(
    wins_src,
    "static sys_socket_t WINIPv6_OpenSocketInternal (int port, qboolean join_multicast, qboolean quiet)",
    "sys_socket_t  WINIPv6_CheckNewConnections",
)
WINS_LEAK_TEST = r'''
#include <winsock2.h>
#include <ws2tcpip.h>
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef unsigned char byte;
typedef int qboolean;
#define true 1
#define false 0
typedef SOCKET sys_socket_t;
#define SOCKETERRNO WSAGetLastError()
#define socketerror(x) "wsaerr"

struct qsockaddr {
    short qsa_family;
    unsigned char qsa_data[62];
};

static unsigned long bindAddrv4 = 0;
static struct in6_addr bindAddrv6;
static struct sockaddr_in6 broadcastaddrv6;
static qboolean ipv4Available = true;
static qboolean ipv6Available = true;
static int warn_count = 0;
static int close_count = 0;
static int mcast_join_count = 0;

static const char *WINS_AddrToString(struct qsockaddr *addr, qboolean masked) {
    (void)addr; (void)masked; return "loopback:0";
}
static void Con_SafePrintf(const char *fmt, ...) { (void)fmt; }
static void Con_Warning(const char *fmt, ...) { (void)fmt; warn_count++; }

static int tracked_closesocket(SOCKET s) {
    close_count++;
    return closesocket(s);
}
static int tracked_setsockopt(SOCKET s, int level, int optname, const char *optval, int optlen) {
    if (level == IPPROTO_IPV6 && optname == IPV6_JOIN_GROUP)
        mcast_join_count++;
    return setsockopt(s, level, optname, optval, optlen);
}
#define closesocket tracked_closesocket
#define setsockopt tracked_setsockopt
''' + WINS_V4_OPEN_BLOCK + "\n" + WINS_V6_OPEN_BLOCK + r'''
#undef closesocket
#undef setsockopt

int main(void) {
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    bindAddrv4 = htonl(INADDR_LOOPBACK);
    bindAddrv6 = in6addr_loopback;
    memset(&broadcastaddrv6, 0, sizeof(broadcastaddrv6));
    broadcastaddrv6.sin6_addr.s6_addr[0] = 0xff;
    broadcastaddrv6.sin6_addr.s6_addr[1] = 0x03;
    broadcastaddrv6.sin6_addr.s6_addr[15] = 0x01;

    {
        SOCKET occupier = WINIPv4_OpenSocket(0);
        assert(occupier != INVALID_SOCKET);
        struct sockaddr_in addr;
        int alen = (int)sizeof(addr);
        assert(getsockname(occupier, (struct sockaddr *)&addr, &alen) == 0);
        int occupied_port = ntohs(addr.sin_port);

        warn_count = 0;
        close_count = 0;
        assert(WINIPv4_OpenSocket(occupied_port) == INVALID_SOCKET);
        assert(warn_count == 1);
        assert(close_count == 1);

        warn_count = 0;
        close_count = 0;
        assert(WINIPv4_OpenProbeSocket(occupied_port) == INVALID_SOCKET);
        assert(warn_count == 0);
        assert(close_count == 1);

        closesocket(occupier);
    }

    {
        mcast_join_count = 0;
        SOCKET occupier6 = WINIPv6_OpenSocket(0);
        assert(occupier6 != INVALID_SOCKET);
        assert(mcast_join_count == 1);

        struct sockaddr_in6 addr6;
        int alen6 = (int)sizeof(addr6);
        assert(getsockname(occupier6, (struct sockaddr *)&addr6, &alen6) == 0);
        int occupied_port6 = ntohs(addr6.sin6_port);

        mcast_join_count = 0;
        SOCKET probe6 = WINIPv6_OpenProbeSocket(0);
        assert(probe6 != INVALID_SOCKET);
        assert(mcast_join_count == 0);
        closesocket(probe6);

        warn_count = 0;
        close_count = 0;
        assert(WINIPv6_OpenSocket(occupied_port6) == INVALID_SOCKET);
        assert(warn_count == 1);
        assert(close_count == 1);

        warn_count = 0;
        close_count = 0;
        assert(WINIPv6_OpenProbeSocket(occupied_port6) == INVALID_SOCKET);
        assert(warn_count == 0);
        assert(close_count == 1);

        closesocket(occupier6);
    }

    WSACleanup();
    printf("PASS 16: Windows IPv4 + IPv6 OpenSocket/OpenProbeSocket bind-failure closesocket (0 leaks, quiet probe, no IPv6 multicast join on probe)\n");
    return 0;
}
'''


class UDPServerV4(socketserver.ThreadingUDPServer):
    daemon_threads = True
    allow_reuse_address = True


class UDPServerV6(socketserver.ThreadingUDPServer):
    address_family = socket.AF_INET6
    daemon_threads = True
    allow_reuse_address = True


def extract_getinfo_challenge(packet):
    text = packet[4:].decode("ascii", errors="ignore").strip()
    parts = text.split(None, 1)
    return parts[1].strip() if len(parts) == 2 else ""


def send_reply(sock, client_address, is_getinfo, challenge=""):
    if is_getinfo:
        body = "\\hostname\\mock"
        if challenge:
            body += f"\\challenge\\{challenge}"
        reply = b"\xff\xff\xff\xffinfoResponse\n" + body.encode("ascii")
    else:
        body = b"\x83mock:26000\0mock\0start\0" + bytes([0, 16, 3])
        reply = struct.pack("!I", 0x80000000 | (len(body) + 4)) + body
    sock.sendto(reply, client_address)


class MockHandler(socketserver.BaseRequestHandler):
    def handle(self):
        packet, sock = self.request
        mode = self.server.mode
        src_port = self.client_address[1]
        is_getinfo = packet.startswith(b"\xff\xff\xff\xffgetinfo")
        is_nq = len(packet) >= 5 and packet[4] == 2
        challenge = extract_getinfo_challenge(packet) if is_getinfo else ""

        if mode == "silent":
            return

        if mode == "ecmp":
            if not is_getinfo:
                return
            delay = 0.012 if (src_port % 8) == 0 else 0.055
            time.sleep(delay)
            send_reply(sock, self.client_address, True, challenge)
            return

        if mode in ("tick50_same", "tick50_jitter_loss", "tick50_faster8"):
            if not is_getinfo:
                return
            with self.server.lock:
                if mode == "tick50_jitter_loss":
                    drop = self.server.rng.random() < 0.05
                    jit_up = self.server.rng.uniform(-0.003, 0.003)
                    jit_dn = self.server.rng.uniform(-0.003, 0.003)
                else:
                    drop = False
                    jit_up = jit_dn = 0.0
            if drop:
                return
            if mode == "tick50_faster8" and (src_port % 8) == 0:
                one_way = 0.020  # 40ms RTT (8ms faster than 48ms)
            else:
                one_way = 0.024  # 48ms RTT
            t_arr = time.perf_counter() + max(0.001, one_way + jit_up)
            tick = 0.050
            k = math.ceil((t_arr - self.server.tick_origin) / tick)
            t_tick = self.server.tick_origin + k * tick
            t_send = t_tick + max(0.001, one_way + jit_dn)
            wait = t_send - time.perf_counter()
            if wait > 0:
                time.sleep(wait)
            send_reply(sock, self.client_address, True, challenge)
            return

        if mode == "fallback_finalist":
            # Up to 4 ports with (port % 16 == 1): Candidate A (12ms, drops confirmation probe #2 -> 4/5).
            # Ports with (port % 16 == 0): Candidate B (30ms, 5/5 replies).
            # All other ports (including current live socket % 16 == 2): 82ms, reliable.
            # Capping Candidate A at 4 ports guarantees both A and B make the 8-finalist cut.
            if not is_getinfo:
                return
            with self.server.lock:
                seen = self.server.port_counts.get(src_port, 0) + 1
                self.server.port_counts[src_port] = seen
                if (src_port % 16) == 1 and len(self.server.cand_a_ports) < 4:
                    self.server.cand_a_ports.add(src_port)
                is_cand_a = src_port in self.server.cand_a_ports
            if is_cand_a:
                if seen == 3:  # confirmation probe #2 dropped -> 4/5!
                    return
                time.sleep(0.012)
            elif (src_port % 16) == 0:
                time.sleep(0.030)
            else:
                time.sleep(0.082)
            send_reply(sock, self.client_address, True, challenge)
            return

        if mode == "challenge_required":
            if not is_getinfo or not challenge:
                return
            time.sleep(0.010)
            send_reply(sock, self.client_address, True, challenge)
            return

        if mode == "nq_only":
            if not is_nq:
                return
            time.sleep(0.012)
            send_reply(sock, self.client_address, False)
            return

        if mode == "fast_v4":
            if not is_getinfo:
                return
            time.sleep(0.012)
            send_reply(sock, self.client_address, True, challenge)
            return

        if mode == "blackout":
            if not is_getinfo:
                return
            with self.server.lock:
                self.server.count += 1
                n = self.server.count
            if n <= 12:
                time.sleep(0.010)
                send_reply(sock, self.client_address, True, challenge)
            return

        if mode == "confirm_drop":
            if not is_getinfo:
                return
            with self.server.lock:
                if self.server.endpoint_port is None:
                    self.server.endpoint_port = src_port
                is_endpoint = (src_port == self.server.endpoint_port)
                seen = self.server.port_counts.get(src_port, 0) + 1
                self.server.port_counts[src_port] = seen
            if is_endpoint:
                time.sleep(0.012)
                send_reply(sock, self.client_address, True, challenge)
                return
            is_trap = (src_port % 16) == 1
            if seen == 1 or not is_trap:
                delay = 0.008 if is_trap else 0.018
                time.sleep(delay)
                send_reply(sock, self.client_address, True, challenge)
            return

        if mode in ("late_getinfo", "late_nq"):
            want_getinfo = (mode == "late_getinfo")
            if want_getinfo and not is_getinfo:
                return
            if not want_getinfo and not is_nq:
                return
            with self.server.lock:
                if self.server.endpoint_port is None:
                    self.server.endpoint_port = src_port
                is_endpoint = (src_port == self.server.endpoint_port)
                seen = self.server.port_counts.get(src_port, 0) + 1
                self.server.port_counts[src_port] = seen
            if is_endpoint or seen == 1:
                time.sleep(0.010)
                send_reply(sock, self.client_address, want_getinfo, challenge)
                return
            if seen == 2:
                time.sleep(0.230)
                send_reply(sock, self.client_address, want_getinfo, challenge)
            elif seen == 3:
                return
            else:
                time.sleep(0.010)
                send_reply(sock, self.client_address, want_getinfo, challenge)
            return

        if mode == "backoff":
            if not is_getinfo:
                return
            now = time.perf_counter()
            with self.server.lock:
                if self.server.endpoint_port is None:
                    self.server.endpoint_port = src_port
                is_endpoint = (src_port == self.server.endpoint_port)
                if not is_endpoint:
                    self.server.discovery_timestamps.append(now)
            if is_endpoint:
                time.sleep(0.010)
                send_reply(sock, self.client_address, True, challenge)
            return


def compile_test(source_text, path, name="test", extra_sources=True):
    source = path / f"{name}.c"
    binary = path / (f"{name}.exe" if os.name == "nt" else name)
    source.write_text(source_text, encoding="utf-8")
    if os.name == "nt":
        vs = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Microsoft Visual Studio"
        devcmds = sorted(vs.glob("*/*/Common7/Tools/VsDevCmd.bat"))
        if not devcmds:
            raise RuntimeError("Visual Studio C compiler not found")
        build = path / f"build_{name}.cmd"
        extras = f'"{ROOT / "Quake/net_address.c"}" "{ROOT / "Quake/strlcpy.c"}"' if extra_sources else ""
        libs = f'/LIBPATH:"{ROOT / "Windows/SDL3/lib/x64"}" SDL3.lib ws2_32.lib' if extra_sources else "ws2_32.lib"
        build.write_text(
            "@echo off\n"
            f'call "{devcmds[-1]}" -arch=x64 -host_arch=x64 >nul\n'
            "if errorlevel 1 exit /b %errorlevel%\n"
            f'cl /nologo /O2 /Gy /std:c11 /W3 /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_DEPRECATE '
            f'/I"{ROOT / "Quake"}" /I"{ROOT / "Windows/SDL3/include"}" '
            f'"{source}" {extras} '
            f'/Fe:"{binary}" /link /OPT:REF {libs}\n',
            encoding="utf-8",
        )
        subprocess.run([os.environ.get("COMSPEC", "cmd.exe"), "/d", "/c", str(build)], cwd=path, check=True)
        if extra_sources:
            shutil.copy2(ROOT / "Windows/SDL3/lib/x64/SDL3.dll", path / "SDL3.dll")
    else:
        flags = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "sdl3"], text=True))
        srcs = [str(source)]
        if extra_sources:
            srcs += [str(ROOT / "Quake/net_address.c"), str(ROOT / "Quake/strlcpy.c")]
        subprocess.run(
            [os.environ.get("CC", "cc"), "-O2", "-std=gnu11", "-Wall", "-Wextra",
             "-Wno-unused-function", "-I", str(ROOT / "Quake"), *srcs, "-o", str(binary), *flags],
            check=True,
        )
    return binary


def start_mock(cls, bind_addr, mode):
    server = cls(bind_addr, MockHandler)
    server.mode = mode
    server.lock = threading.Lock()
    server.count = 0
    server.endpoint_port = None
    server.port_counts = {}
    server.cand_a_ports = set()
    server.discovery_timestamps = []
    server.tick_origin = time.perf_counter()
    server.rng = random.Random(12345)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def main():
    build_root = ROOT / ".codex-build"
    build_root.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="port-ping-probe-", dir=build_root) as tmp:
        path = Path(tmp).resolve()
        binary = compile_test(SOURCE, path, "probe_test", extra_sources=True)
        leak_binary = compile_test(WINS_LEAK_TEST, path, "wins_leak_test", extra_sources=False) if os.name == "nt" else None

        servers = []
        try:
            s_ecmp = start_mock(UDPServerV4, ("127.0.0.1", 0), "ecmp")
            s_nq = start_mock(UDPServerV4, ("127.0.0.1", 0), "nq_only")
            s_bo = start_mock(UDPServerV4, ("127.0.0.1", 0), "blackout")
            s_cd = start_mock(UDPServerV4, ("127.0.0.1", 0), "confirm_drop")
            s_v4 = start_mock(UDPServerV4, ("127.0.0.1", 0), "fast_v4")
            s_v6 = start_mock(UDPServerV6, ("::1", 0), "silent")
            s_lg = start_mock(UDPServerV4, ("127.0.0.1", 0), "late_getinfo")
            s_ln = start_mock(UDPServerV4, ("127.0.0.1", 0), "late_nq")
            s_bk = start_mock(UDPServerV4, ("127.0.0.1", 0), "backoff")
            s_cr = start_mock(UDPServerV4, ("127.0.0.1", 0), "challenge_required")
            s_t50_same = start_mock(UDPServerV4, ("127.0.0.1", 0), "tick50_same")
            s_t50_jl = start_mock(UDPServerV4, ("127.0.0.1", 0), "tick50_jitter_loss")
            s_t50_f8 = start_mock(UDPServerV4, ("127.0.0.1", 0), "tick50_faster8")
            s_ff_m1 = start_mock(UDPServerV4, ("127.0.0.1", 0), "fallback_finalist")
            s_ff_m2 = start_mock(UDPServerV4, ("127.0.0.1", 0), "fallback_finalist")
            servers = [s_ecmp, s_nq, s_bo, s_cd, s_v4, s_v6, s_lg, s_ln, s_bk, s_cr, s_t50_same, s_t50_jl, s_t50_f8, s_ff_m1, s_ff_m2]

            args = [
                str(binary),
                f"127.0.0.1:{s_ecmp.server_address[1]}",
                f"127.0.0.1:{s_nq.server_address[1]}",
                f"127.0.0.1:{s_bo.server_address[1]}",
                f"127.0.0.1:{s_cd.server_address[1]}",
                str(s_v4.server_address[1]),
                str(s_v6.server_address[1]),
                f"127.0.0.1:{s_lg.server_address[1]}",
                f"127.0.0.1:{s_ln.server_address[1]}",
                f"127.0.0.1:{s_bk.server_address[1]}",
                f"127.0.0.1:{s_cr.server_address[1]}",
                f"127.0.0.1:{s_t50_same.server_address[1]}",
                f"127.0.0.1:{s_t50_jl.server_address[1]}",
                f"127.0.0.1:{s_t50_f8.server_address[1]}",
                f"127.0.0.1:{s_ff_m1.server_address[1]}",
                f"127.0.0.1:{s_ff_m2.server_address[1]}",
            ]
            subprocess.run(args, check=True, timeout=90)

            ts = sorted(s_bk.discovery_timestamps)
            assert len(ts) == 6, f"expected 6 discovery sends on backoff server, got {len(ts)}"
            gaps_ms = [(ts[i] - ts[i - 1]) * 1000.0 for i in range(1, len(ts))]
            min_gap = min(gaps_ms)
            max_gap = max(gaps_ms)
            assert min_gap >= 230.0, f"backoff violated 250ms delay floor! gaps={gaps_ms}"
            assert gaps_ms[-1] >= 330.0, f"expected backoff growth after 3 timeouts, gaps={gaps_ms}"
            print(f"PASS 13b: Verified individual backoff send gaps: {[round(g, 1) for g in gaps_ms]} ms (min {min_gap:.1f}ms >= 230ms, backed off to {max_gap:.1f}ms)")

            if leak_binary:
                subprocess.run([str(leak_binary)], check=True, timeout=10)
        finally:
            for s in servers:
                s.shutdown()
                s.server_close()


if __name__ == "__main__":
    main()
