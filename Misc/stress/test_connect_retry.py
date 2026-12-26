"""Deterministic unit tests for datagram connect handshake retries and Winsock
address-size / SIO_UDP_CONNRESET fixes.

Extracts the live production connect state machine directly from Quake/net_dgrm.c
so renames or timing regressions fail loudly.

Run with:
    python Misc/stress/test_connect_retry.py
"""

from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
dgrm_src = (ROOT / "Quake/net_dgrm.c").read_text(encoding="utf-8", errors="replace")
udp_src = (ROOT / "Quake/net_udp.c").read_text(encoding="utf-8", errors="replace")
wins_src = (ROOT / "Quake/net_wins.c").read_text(encoding="utf-8", errors="replace")

# Verify Winsock fixes are present in Quake/net_wins.c
assert "SIO_UDP_CONNRESET" in wins_src, "WINS_DisableUdpConnReset missing"
assert wins_src.count("WINS_DisableUdpConnReset (newsocket);") == 2, (
    "Both WINIPv4_OpenSocket and WINIPv6_OpenSocket must call WINS_DisableUdpConnReset"
)
assert "addrsize = (int)sizeof(struct sockaddr_in);" in wins_src, (
    "WINS_Write must use exact sockaddr_in size for AF_INET"
)
assert "addrsize = (int)sizeof(struct sockaddr_in6);" in wins_src, (
    "WINS_Write must use exact sockaddr_in6 size for AF_INET6"
)
assert "sizeof(struct qsockaddr));" not in wins_src[
    wins_src.index("int WINS_Write"):wins_src.index("unsigned short ntohs_v6word")
], "WINS_Write must not pass sizeof(struct qsockaddr) to sendto"

# Verify no QW newline in DP getchallenge anywhere in connect code
connect_start = dgrm_src.index("#define DATAGRAM_CONNECT_ATTEMPT_TIMEOUT")
connect_end = dgrm_src.index("qsocket_t *Datagram_Connect (const char *host)")
connect_code = dgrm_src[connect_start:connect_end]
assert r"\xff\xff\xff\xffgetchallenge\n" not in connect_code, (
    "Async connect must not send QW getchallenge with trailing newline"
)


def extract_block(text, start_marker, end_marker):
    a = text.index(start_marker)
    b = text.index(end_marker, a)
    return text[a:b]


# Extract live helpers, _Datagram_Connect, and the full async connect state machine
# (skipping only the SDL resolver thread wrapper which we stub deterministically).
helpers_and_sync = extract_block(
    dgrm_src,
    "#define DATAGRAM_CONNECT_ATTEMPT_TIMEOUT",
    "typedef enum\n{\n\tDATAGRAM_CONNECT_PHASE_IDLE",
)
async_decls = extract_block(
    dgrm_src,
    "typedef enum\n{\n\tDATAGRAM_CONNECT_PHASE_IDLE",
    "static int Datagram_ConnectResolverWorker",
)
async_impl = extract_block(
    dgrm_src,
    "static void Datagram_ConnectAsyncSetReason",
    "qsocket_t *Datagram_Connect (const char *host)",
)

HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char byte;
typedef int qboolean;
typedef int sys_socket_t;
typedef struct { int value; } SDL_AtomicInt;
typedef void SDL_Thread;

#define true 1
#define false 0
#define INVALID_SOCKET (-1)
#define MAX_NET_DRIVERS 8
#define MAX_SERVER_ADDRESS_LEN 256
#define NET_NAMELEN 64
#define NET_MAXMESSAGE 65535
#define NETFLAG_LENGTH_MASK 0x0000ffff
#define NETFLAG_CTL 0x80000000u
#define NET_PROTOCOL_VERSION 3
#define CCREQ_CONNECT 0x01
#define CCREP_ACCEPT 0x81
#define CCREP_REJECT 0x82
#define CCREP_SERVER_INFO 0x83
#define MOD_PROQUAKE 1
#define PQF_CHEATFREE 0x02
#define PQF_IGNOREPORT 0x80

#define q_min(a,b) ((a) < (b) ? (a) : (b))
#define q_max(a,b) ((a) > (b) ? (a) : (b))

typedef enum {
    NET_CONNECT_FAILED = -1,
    NET_CONNECT_PENDING = 0,
    NET_CONNECT_COMPLETE = 1
} net_connect_result_t;

typedef enum {
    NET_HOST_HOSTNAME = 0,
    NET_HOST_IPV4 = 1,
    NET_HOST_IPV6 = 2
} net_host_kind_t;

typedef struct {
    net_host_kind_t kind;
    char host[MAX_SERVER_ADDRESS_LEN];
    int port;
    qboolean port_explicit;
} net_endpoint_t;

struct qsockaddr {
    short qsa_family;
    unsigned char qsa_data[62];
};

typedef struct qsocket_s {
    int driver;
    int landriver;
    sys_socket_t socket;
    struct qsockaddr addr;
    char trueaddress[NET_NAMELEN];
    char maskedaddress[NET_NAMELEN];
    char resolvedaddress[NET_NAMELEN];
    double lastMessageTime;
    qboolean proquake_angle_hack;
} qsocket_t;

typedef struct {
    byte *data;
    int maxsize;
    int cursize;
} sizebuf_t;

typedef struct {
    const char *name;
    const char *string;
    float value;
} cvar_t;

typedef struct {
    const char *name;
    qboolean initialized;
    sys_socket_t (*Open_Socket)(int port);
    int (*Close_Socket)(sys_socket_t sock);
    int (*Connect)(sys_socket_t sock, struct qsockaddr *addr);
    int (*Read)(sys_socket_t sock, byte *buf, int len, struct qsockaddr *addr);
    int (*Write)(sys_socket_t sock, byte *buf, int len, struct qsockaddr *addr);
    const char *(*AddrToString)(struct qsockaddr *addr, qboolean masked);
    int (*GetNameFromAddr)(struct qsockaddr *addr, char *name);
    int (*GetAddrFromName)(const char *name, struct qsockaddr *addr);
    int (*AddrCompare)(struct qsockaddr *addr1, struct qsockaddr *addr2);
    int (*SetSocketPort)(struct qsockaddr *addr, int port);
} net_landriver_t;

#define dfunc net_landrivers[net_landriverlevel]
#define Q_memcpy memcpy
#define Q_strcpy strcpy

static byte net_message_buf[4096];
static sizebuf_t net_message = { net_message_buf, sizeof(net_message_buf), 0 };
static int msg_readcount;
static qboolean msg_badread;

static cvar_t password = { "password", "", 0.0f };
static cvar_t cl_name = { "_cl_name", "player", 0.0f };
static cvar_t com_protocolname = { "com_protocolname", "QUAKE", 0.0f };
static cvar_t net_connectattempts = { "net_connectattempts", "3", 3.0f };

static int net_landriverlevel = 0;
static int net_driverlevel = 0;
static int myDriverLevel = 1;
static int net_numlandrivers = 1;
static int net_hostport = 26000;
static double net_time = 0.0;
static qboolean m_return_onerror = false;
static int m_return_state = 0;
static int m_state = 0;
static int key_dest = 0;
enum { key_menu = 1 };
static char m_return_reason[64];

static int still_trying_count = 0;
static int proquake_warn_count = 0;
static char last_still_trying[128];
static char last_con_line[256];

static int SDL_GetAtomicInt(SDL_AtomicInt *a) { return a->value; }
static void SDL_SetAtomicInt(SDL_AtomicInt *a, int v) { a->value = v; }

static size_t q_strlcpy(char *dst, const char *src, size_t size) {
    size_t len = strlen(src);
    if (size) {
        size_t copy = len >= size ? size - 1 : len;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}

static int q_snprintf(char *out, size_t size, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(out, size, fmt, args);
    va_end(args);
    return n;
}

static const char *va(const char *fmt, ...) {
    static char bufs[4][1024];
    static int idx = 0;
    char *b = bufs[idx++ & 3];
    va_list args;
    va_start(args, fmt);
    vsnprintf(b, 1024, fmt, args);
    va_end(args);
    return b;
}

static int BigLong(int l) {
    unsigned int u = (unsigned int)l;
    return (int)(((u & 0xffu) << 24) | ((u & 0xff00u) << 8) |
                 ((u & 0xff0000u) >> 8) | ((u & 0xff000000u) >> 24));
}

static int Com_BlockChecksum(const void *buffer, int length) {
    (void)buffer;
    return 0x12340000 + length;
}

static void SZ_Clear(sizebuf_t *buf) { buf->cursize = 0; }
static void MSG_WriteByte(sizebuf_t *sb, int c) { sb->data[sb->cursize++] = (byte)c; }
static void MSG_WriteLong(sizebuf_t *sb, int c) {
    sb->data[sb->cursize++] = (byte)(c & 0xff);
    sb->data[sb->cursize++] = (byte)((c >> 8) & 0xff);
    sb->data[sb->cursize++] = (byte)((c >> 16) & 0xff);
    sb->data[sb->cursize++] = (byte)((c >> 24) & 0xff);
}
static void MSG_WriteString(sizebuf_t *sb, const char *s) {
    size_t n = strlen(s) + 1;
    memcpy(sb->data + sb->cursize, s, n);
    sb->cursize += (int)n;
}

static void MSG_BeginReading(void) { msg_readcount = 0; msg_badread = false; }
static int MSG_ReadByte(void) {
    if (msg_readcount >= net_message.cursize) { msg_badread = true; return -1; }
    return net_message.data[msg_readcount++];
}
static int MSG_ReadLong(void) {
    if (msg_readcount + 4 > net_message.cursize) { msg_badread = true; return -1; }
    int c = net_message.data[msg_readcount] |
            (net_message.data[msg_readcount + 1] << 8) |
            (net_message.data[msg_readcount + 2] << 16) |
            (net_message.data[msg_readcount + 3] << 24);
    msg_readcount += 4;
    return c;
}
static const char *MSG_ReadString(void) {
    static char out[1024];
    int n = 0;
    while (msg_readcount < net_message.cursize && n < (int)sizeof(out) - 1) {
        int c = MSG_ReadByte();
        if (c <= 0) break;
        out[n++] = (char)c;
    }
    out[n] = '\0';
    return out;
}

static void Con_Printf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(last_con_line, sizeof(last_con_line), fmt, args);
    va_end(args);
}
static void Con_SafePrintf(const char *fmt, ...) {
    char tmp[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    q_strlcpy(last_con_line, tmp, sizeof(last_con_line));
    if (!strncmp(tmp, "still trying...", 15)) {
        still_trying_count++;
        q_strlcpy(last_still_trying, tmp, sizeof(last_still_trying));
    }
}
static void Con_DPrintf(const char *fmt, ...) { (void)fmt; }
static void Con_DWarning(const char *fmt, ...) {
    char tmp[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    if (strstr(tmp, "ProQuake angle hack"))
        proquake_warn_count++;
}
static void SCR_UpdateScreen(void) {}
static void IN_UpdateGrabs(void) {}
static const char *StrAddr(struct qsockaddr *addr) { (void)addr; return "127.0.0.1:26000"; }
static const char *Strip_Port(const char *host) { return host; }

static qboolean NET_ParseEndpoint(const char *host, int defport, net_endpoint_t *out) {
    memset(out, 0, sizeof(*out));
    out->kind = NET_HOST_IPV4;
    q_strlcpy(out->host, host, sizeof(out->host));
    out->port = defport;
    out->port_explicit = true;
    return true;
}
static qboolean NET_FormatEndpoint(const net_endpoint_t *ep, qboolean with_port, char *out, size_t sz) {
    (void)with_port;
    q_strlcpy(out, ep->host, sz);
    return true;
}
static qboolean NET_PortPingProbe_GetPendingTarget(int *ld, struct qsockaddr *addr) { (void)ld; (void)addr; return false; }
static sys_socket_t NET_PortPingProbe_TakePendingSocket(int ld, int *port) { (void)ld; *port = 0; return INVALID_SOCKET; }
static qboolean NET_PortPingProbe_TakeResolutionFailure(const char *host) { (void)host; return false; }
static void NET_PortPingProbe_ClearPendingSocket(void) {}

static qsocket_t qsock_pool;
static qboolean qsock_in_use = false;
static qsocket_t *NET_NewQSocket(void) {
    assert(!qsock_in_use);
    qsock_in_use = true;
    memset(&qsock_pool, 0, sizeof(qsock_pool));
    return &qsock_pool;
}
static void NET_FreeQSocket(qsocket_t *s) { assert(s == &qsock_pool); qsock_in_use = false; }

/* Simulated network & server */
typedef enum {
    SIM_DIRECT = 0,
    SIM_DROP_FIRST_ACCEPT,     /* Server accepts pkt #1, reply lost; server enforces 2.0s NQ dup window */
    SIM_TUNNEL_BLACKOUT,       /* All packets dropped until blackout_until */
    SIM_SILENT,                /* Unreachable server */
    SIM_DP_CHALLENGE,          /* DP challenge/connect/accept server */
    SIM_DP_REJECT,             /* DP/FTE server replying "reject Server is full.\n" */
    SIM_DP_REJECT_NQ_ACCEPT,   /* Dual server rejecting DP challenge but accepting NQ */
    SIM_QW_SERVER,             /* QuakeWorld server replying c12345 */
    SIM_STRAY_SERVER_INFO      /* Late CCREP_SERVER_INFO arrives right before CCREP_ACCEPT */
} sim_mode_t;

typedef struct {
    double deliver_at;
    byte data[512];
    int len;
} sim_pkt_t;

static double sim_now = 0.0;
static double sim_auto_step = 0.0;
static sim_mode_t sim_mode = SIM_DIRECT;
static double sim_rtt = 0.04;
static double sim_blackout_until = 0.0;
static qboolean sim_server_has_slot = false;
static double sim_server_connecttime = 0.0;
static int sim_ccreq_count = 0;
static double sim_ccreq_times[64];
static int sim_getchallenge_count = 0;
static int sim_getname_count = 0;
static qboolean sim_saw_qw_newline = false;
static char sim_last_dp_connect[512];
static sim_pkt_t sim_queue[32];
static int sim_queue_len = 0;

static void sim_reset(sim_mode_t mode, double rtt, double blackout_until) {
    sim_now = 0.0;
    sim_auto_step = 0.0;
    net_time = 0.0;
    sim_mode = mode;
    sim_rtt = rtt;
    sim_blackout_until = blackout_until;
    sim_server_has_slot = false;
    sim_server_connecttime = 0.0;
    sim_ccreq_count = 0;
    sim_getchallenge_count = 0;
    sim_getname_count = 0;
    sim_saw_qw_newline = false;
    sim_last_dp_connect[0] = '\0';
    sim_queue_len = 0;
    still_trying_count = 0;
    proquake_warn_count = 0;
    last_still_trying[0] = '\0';
    last_con_line[0] = '\0';
    m_return_reason[0] = '\0';
    qsock_in_use = false;
}

static void sim_enqueue(double at, const byte *data, int len) {
    assert(sim_queue_len < 32);
    sim_queue[sim_queue_len].deliver_at = at;
    memcpy(sim_queue[sim_queue_len].data, data, (size_t)len);
    sim_queue[sim_queue_len].len = len;
    sim_queue_len++;
}

static void sim_enqueue_server_info(double at) {
    byte pkt[32];
    const byte body[] = "\x83mock:26000\0mock\0start\0\0\x10\x03";
    int len = 4 + (int)sizeof(body) - 1;
    int hdr = BigLong((int)(NETFLAG_CTL | (unsigned int)len));
    memcpy(pkt, &hdr, 4);
    memcpy(pkt + 4, body, sizeof(body) - 1);
    sim_enqueue(at, pkt, len);
}

static void sim_enqueue_accept(double at) {
    byte pkt[16];
    int len = 4 + 1 + 4 + 3;
    int hdr = BigLong((int)(NETFLAG_CTL | (unsigned int)len));
    memcpy(pkt, &hdr, 4);
    pkt[4] = CCREP_ACCEPT;
    int port = 26000;
    memcpy(pkt + 5, &port, 4);
    pkt[9] = MOD_PROQUAKE;
    pkt[10] = 30;
    pkt[11] = PQF_IGNOREPORT;
    sim_enqueue(at, pkt, len);
}

static double SetNetTime(void) {
    net_time = sim_now;
    return net_time;
}

static sys_socket_t mock_open(int port) { (void)port; return 42; }
static int mock_close(sys_socket_t sock) { (void)sock; return 0; }
static int mock_connect(sys_socket_t sock, struct qsockaddr *addr) { (void)sock; (void)addr; return 0; }
static const char *mock_addr2str(struct qsockaddr *addr, qboolean masked) { (void)addr; (void)masked; return "127.0.0.1:26000"; }
static int mock_getname(struct qsockaddr *addr, char *name) {
    (void)addr;
    sim_getname_count++;
    q_strlcpy(name, "127.0.0.1:26000", NET_NAMELEN);
    return 0;
}
static int mock_getaddr(const char *name, struct qsockaddr *addr) {
    (void)name;
    memset(addr, 0, sizeof(*addr));
    addr->qsa_family = 2; /* AF_INET */
    addr->qsa_data[0] = 0x65; addr->qsa_data[1] = 0x90;
    addr->qsa_data[2] = 127; addr->qsa_data[5] = 1;
    return 0;
}
static int mock_cmp(struct qsockaddr *a, struct qsockaddr *b) { return memcmp(a, b, sizeof(*a)) == 0 ? 0 : -1; }
static int mock_setport(struct qsockaddr *a, int port) { (void)a; (void)port; return 0; }

static int mock_write(sys_socket_t sock, byte *buf, int len, struct qsockaddr *addr) {
    (void)sock; (void)addr;
    if (len >= 4 && buf[0] == 0xff && buf[1] == 0xff && buf[2] == 0xff && buf[3] == 0xff) {
        if (len >= 16 && !memcmp(buf + 4, "getchallenge", 12)) {
            sim_getchallenge_count++;
            if (len > 16 && buf[16] == '\n')
                sim_saw_qw_newline = true;
            if (sim_mode == SIM_DP_CHALLENGE && sim_now >= sim_blackout_until) {
                const char *ch = "\xff\xff\xff\xff""challenge 987654321";
                sim_enqueue(sim_now + sim_rtt, (const byte *)ch, (int)strlen(ch) + 1);
            } else if (sim_mode == SIM_DP_REJECT || sim_mode == SIM_DP_REJECT_NQ_ACCEPT) {
                const char *rej = "\xff\xff\xff\xff""reject Server is full.\n";
                sim_enqueue(sim_now + sim_rtt, (const byte *)rej, (int)strlen(rej) + 1);
            } else if (sim_mode == SIM_QW_SERVER) {
                const char *qw = "\xff\xff\xff\xff""c12345";
                sim_enqueue(sim_now + sim_rtt, (const byte *)qw, (int)strlen(qw) + 1);
            }
        } else if (len > 12 && !memcmp(buf + 4, "connect\\", 8)) {
            int copy = len < (int)sizeof(sim_last_dp_connect) - 1 ? len : (int)sizeof(sim_last_dp_connect) - 1;
            memcpy(sim_last_dp_connect, buf, (size_t)copy);
            sim_last_dp_connect[copy] = '\0';
            if (sim_mode == SIM_DP_CHALLENGE) {
                const char *acc = "\xff\xff\xff\xff""accept";
                sim_enqueue(sim_now + sim_rtt, (const byte *)acc, (int)strlen(acc) + 1);
            }
        }
        return len;
    }

    if (len >= 5 && buf[4] == CCREQ_CONNECT) {
        if (sim_ccreq_count < 64)
            sim_ccreq_times[sim_ccreq_count] = sim_now;
        sim_ccreq_count++;

        if (sim_mode == SIM_SILENT || sim_mode == SIM_DP_CHALLENGE ||
            sim_mode == SIM_DP_REJECT || sim_mode == SIM_QW_SERVER)
            return len;

        if (sim_mode == SIM_DP_REJECT_NQ_ACCEPT) {
            /* Reject DP on the first burst; accept NQ on the next resend. */
            if (sim_ccreq_count >= 2)
                sim_enqueue_accept(sim_now + sim_rtt);
            return len;
        }

        if (sim_mode == SIM_TUNNEL_BLACKOUT && sim_now < sim_blackout_until)
            return len;

        if (sim_mode == SIM_DROP_FIRST_ACCEPT) {
            double arrival = sim_now + sim_rtt * 0.5;
            if (!sim_server_has_slot) {
                sim_server_has_slot = true;
                sim_server_connecttime = arrival;
                /* First CCREP_ACCEPT reply is dropped by WTFast/NAT! */
                return len;
            }
            /* Classic NetQuake server (net_dgrm.c:3690):
             * < 2.0s -> resend duplicate CCREP_ACCEPT;
             * >= 2.0s -> drop old slot and return silently! */
            if (arrival - sim_server_connecttime < 2.0) {
                sim_enqueue_accept(sim_now + sim_rtt);
            } else {
                sim_server_has_slot = false;
            }
            return len;
        }

        if (sim_mode == SIM_STRAY_SERVER_INFO) {
            sim_enqueue_server_info(sim_now + sim_rtt * 0.5);
            sim_enqueue_accept(sim_now + sim_rtt);
            return len;
        }

        /* Direct or post-blackout accept */
        sim_enqueue_accept(sim_now + sim_rtt);
    }
    return len;
}

static int mock_read(sys_socket_t sock, byte *buf, int len, struct qsockaddr *addr) {
    (void)sock;
    for (int i = 0; i < sim_queue_len; i++) {
        if (sim_queue[i].deliver_at <= sim_now + 1e-9) {
            int n = sim_queue[i].len < len ? sim_queue[i].len : len;
            memcpy(buf, sim_queue[i].data, (size_t)n);
            mock_getaddr("127.0.0.1:26000", addr);
            memmove(&sim_queue[i], &sim_queue[i + 1], (size_t)(sim_queue_len - i - 1) * sizeof(sim_pkt_t));
            sim_queue_len--;
            return n;
        }
    }
    sim_now += sim_auto_step;
    return 0;
}

static net_landriver_t net_landrivers[MAX_NET_DRIVERS] = {
    {
        "MockUDP4", true,
        mock_open, mock_close, mock_connect, mock_read, mock_write,
        mock_addr2str, mock_getname, mock_getaddr, mock_cmp, mock_setport
    }
};

''' + helpers_and_sync + async_decls + r'''
static void Datagram_ConnectResolverReapAbandoned(qboolean wait_all) { (void)wait_all; }
static void Datagram_ConnectResolverAbandon(void) {}
static datagram_connect_resolver_t *Datagram_ConnectResolverStart(const char *address, int landriver) {
    (void)address; (void)landriver;
    return NULL;
}
static void Datagram_ConnectResolverConsume(void) {}
''' + async_impl + r'''

static net_connect_result_t run_async_connect(double step, double max_time, qsocket_t **out_sock, const char **out_reason) {
    assert(NET_DatagramConnectStart("127.0.0.1:26000"));
    net_connect_result_t res = NET_CONNECT_PENDING;
    while (sim_now <= max_time) {
        res = NET_DatagramConnectFrame(out_sock, out_reason);
        if (res != NET_CONNECT_PENDING)
            return res;
        sim_now += step;
    }
    return res;
}

int main(void) {
    qsocket_t *sock = NULL;
    const char *reason = NULL;
    net_connect_result_t res;

    /* 1. Healthy direct server (40ms RTT): connects on packet #1, zero resends. */
    sim_reset(SIM_DIRECT, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(sim_ccreq_count == 1);
    assert(sim_getchallenge_count == 1);
    assert(!sim_saw_qw_newline);
    assert(still_trying_count == 0);
    assert(sim_now < 0.10);
    NET_FreeQSocket(sock);

    /* 2. Dropped first CCREP_ACCEPT against classic NetQuake server (2.0s dup window).
     * Previously: waited 2.5s (> 2.0s), server dropped slot silently, waited to 5.0s!
     * Fixed: resends at 0.40s (< 2.0s), server sends duplicate CCREP_ACCEPT immediately! */
    sim_reset(SIM_DROP_FIRST_ACCEPT, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(sim_ccreq_count == 2);
    assert(fabs(sim_ccreq_times[1] - 0.40) < 0.02);
    assert(still_trying_count == 0);
    assert(sim_now < 0.50);
    NET_FreeQSocket(sock);

    /* 3a. WTFast tunnel blackout for 1.2s: connects on 1.65s resend (not 2.5s/5.0s). */
    sim_reset(SIM_TUNNEL_BLACKOUT, 0.04, 1.20);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(still_trying_count == 0);
    assert(sim_now >= 1.20 && sim_now < 1.80);
    NET_FreeQSocket(sock);

    /* 3b. WTFast tunnel blackout for 2.65s: connects on 2.90s resend (not 5.0s). */
    sim_reset(SIM_TUNNEL_BLACKOUT, 0.04, 2.65);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(still_trying_count == 1);
    assert(sim_now >= 2.65 && sim_now < 3.10);
    NET_FreeQSocket(sock);

    /* 3c. WTFast tunnel blackout for 5.60s: still connects at 5.95s (previously failed!). */
    sim_reset(SIM_TUNNEL_BLACKOUT, 0.04, 5.60);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(still_trying_count == 2);
    assert(sim_now >= 5.60 && sim_now < 6.15);
    NET_FreeQSocket(sock);

    /* 4. Unreachable server: preserves 2.5s * 3 = 7.5s budget, 2 "still trying..." lines,
     * no double-send right before attempt rollovers, every consecutive gap < 2.0s. */
    sim_reset(SIM_SILENT, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_FAILED && sock == NULL);
    assert(reason && !strcmp(reason, "No Response"));
    assert(still_trying_count == 2);
    assert(proquake_warn_count == 1); /* printed once per connection, not per resend */
    assert(fabs(sim_now - 7.50) < 0.05);
    assert(sim_ccreq_count == 12); /* 4 sends per 2.5s attempt * 3 attempts */
    for (int i = 1; i < sim_ccreq_count; i++) {
        double gap = sim_ccreq_times[i] - sim_ccreq_times[i - 1];
        assert(gap >= 0.38 && gap <= 0.90);
    }

    /* 5. DP challenge/connect handshake includes password & name and succeeds. */
    password.string = "secret";
    cl_name.string = "woods";
    sim_reset(SIM_DP_CHALLENGE, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(strstr(sim_last_dp_connect, "\\password\\secret") != NULL);
    assert(strstr(sim_last_dp_connect, "\\name\\woods") != NULL);
    NET_FreeQSocket(sock);
    password.string = "";
    cl_name.string = "player";

    /* 6. QuakeWorld server stops sending getchallenge and reports "QuakeWorld server". */
    sim_reset(SIM_QW_SERVER, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_FAILED && sock == NULL);
    assert(reason && !strcmp(reason, "QuakeWorld server"));
    assert(sim_getchallenge_count == 1);

    /* 7. DP/FTE "reject Server is full.\n" reports the reject reason (not "QuakeWorld server")
     * on both async and sync connect paths. */
    sim_reset(SIM_DP_REJECT, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_FAILED && sock == NULL);
    assert(reason && !strcmp(reason, "Server is full."));
    assert(proquake_warn_count == 1);

    {
        struct qsockaddr addr;
        mock_getaddr("127.0.0.1:26000", &addr);
        sim_reset(SIM_DP_REJECT, 0.04, 0.0);
        sim_auto_step = 0.01;
        net_landriverlevel = 0;
        sock = _Datagram_Connect(&addr);
        assert(sock == NULL);
        assert(!strcmp(m_return_reason, "Server is full."));
        assert(proquake_warn_count == 1);
    }

    /* 8. Dual-protocol server rejecting DP challenge still succeeds when NQ accept arrives. */
    sim_reset(SIM_DP_REJECT_NQ_ACCEPT, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(sim_getchallenge_count == 1);
    NET_FreeQSocket(sock);

    /* 9. Sync _Datagram_Connect also recovers from dropped first CCREP_ACCEPT in ~0.40s. */
    {
        struct qsockaddr addr;
        mock_getaddr("127.0.0.1:26000", &addr);
        sim_reset(SIM_DROP_FIRST_ACCEPT, 0.04, 0.0);
        sim_auto_step = 0.01;
        net_landriverlevel = 0;
        sock = _Datagram_Connect(&addr);
        assert(sock != NULL);
        assert(sim_ccreq_count == 2);
        assert(fabs(sim_ccreq_times[1] - 0.40) < 0.02);
        assert(still_trying_count == 0);
        assert(proquake_warn_count == 1);
        assert(sim_now < 0.50);
        NET_FreeQSocket(sock);
    }

    /* 10. Late CCREP_SERVER_INFO arriving during handshake is ignored on BOTH async and sync paths,
     * and GetNameFromAddr is only invoked once per accepted connection. */
    sim_reset(SIM_STRAY_SERVER_INFO, 0.04, 0.0);
    res = run_async_connect(0.01, 10.0, &sock, &reason);
    assert(res == NET_CONNECT_COMPLETE && sock != NULL);
    assert(sim_ccreq_count == 1);
    assert(sim_getname_count == 1);
    assert(strcmp(sock->trueaddress, "127.0.0.1:26000") == 0);
    assert(strcmp(sock->maskedaddress, sock->trueaddress) == 0);
    NET_FreeQSocket(sock);

    {
        struct qsockaddr addr;
        mock_getaddr("127.0.0.1:26000", &addr);
        sim_reset(SIM_STRAY_SERVER_INFO, 0.04, 0.0);
        sim_auto_step = 0.01;
        net_landriverlevel = 0;
        sock = _Datagram_Connect(&addr);
        assert(sock != NULL);
        assert(sim_ccreq_count == 1);
        assert(sim_getname_count == 1);
        assert(strcmp(sock->trueaddress, "127.0.0.1:26000") == 0);
        assert(strcmp(sock->maskedaddress, sock->trueaddress) == 0);
        NET_FreeQSocket(sock);
    }

    (void)datagram_connect_abandoned_resolvers;
    (void)SDL_SetAtomicInt;
    printf("PASS: connect retry (direct 40ms, dropped CCREP_ACCEPT 440ms vs 5040ms, "
           "blackout 1.2s/2.65s/5.6s, unreachable 7.5s/12pkts, DP challenge, "
           "DP reject reason, DP-reject->NQ fallback, QW detect, stray CCREP_SERVER_INFO ignored, single ProQuake warning)\n");
    return 0;
}
'''

UDP_GETNAME_BLOCK = extract_block(
    udp_src,
    "int UDP_GetNameFromAddr (struct qsockaddr *addr, char *name)",
    "//=============================================================================\n\nint UDP4_GetAddrFromName",
)

UDP_GETNAME_HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int qboolean;
#define true 1
#define false 0
#define NET_NAMELEN 128
#define AF_INET 2
#define AF_INET6 10

struct qsockaddr {
    short qsa_family;
    unsigned char qsa_data[62];
};

struct in_addr {
    uint32_t s_addr;
};

struct sockaddr_in {
    short sin_family;
    uint16_t sin_port;
    struct in_addr sin_addr;
    unsigned char sin_zero[8];
};

struct hostent {
    char *h_name;
};

typedef struct {
    const char *name;
    const char *string;
    float value;
} cvar_t;

static cvar_t net_getdomainname = { "net_getdomainname", "0", 0.0f };
static int gethostbyaddr_calls = 0;
static struct hostent fake_hostent = { "quake.example.test" };
static struct hostent *fake_hostent_result = &fake_hostent;

static size_t q_strlcpy(char *dst, const char *src, size_t size) {
    size_t len = strlen(src);
    if (size) {
        size_t copy = len >= size ? size - 1 : len;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}

static struct hostent *mock_gethostbyaddr(const char *addr, int len, int type) {
    (void)addr;
    assert(len == (int)sizeof(struct in_addr));
    assert(type == AF_INET);
    gethostbyaddr_calls++;
    return fake_hostent_result;
}
#define gethostbyaddr mock_gethostbyaddr

static const char *UDP_AddrToString(struct qsockaddr *addr, qboolean masked) {
    (void)masked;
    if (addr->qsa_family == AF_INET6)
        return "[2001:db8::1]:26000";
    return "203.0.113.5:26000";
}
''' + UDP_GETNAME_BLOCK + r'''
#undef gethostbyaddr

int main(void) {
    struct qsockaddr addr4;
    struct qsockaddr addr6;
    char out[NET_NAMELEN];

    memset(&addr4, 0, sizeof(addr4));
    addr4.qsa_family = AF_INET;
    memset(&addr6, 0, sizeof(addr6));
    addr6.qsa_family = AF_INET6;

    /* Default net_getdomainname = 0 skips blocking reverse DNS completely. */
    net_getdomainname.value = 0.0f;
    gethostbyaddr_calls = 0;
    memset(out, 0, sizeof(out));
    assert(UDP_GetNameFromAddr(&addr4, out) == 0);
    assert(gethostbyaddr_calls == 0);
    assert(strcmp(out, "203.0.113.5:26000") == 0);

    /* net_getdomainname = 1 resolves IPv4 via gethostbyaddr when available. */
    net_getdomainname.value = 1.0f;
    fake_hostent_result = &fake_hostent;
    gethostbyaddr_calls = 0;
    memset(out, 0, sizeof(out));
    assert(UDP_GetNameFromAddr(&addr4, out) == 0);
    assert(gethostbyaddr_calls == 1);
    assert(strcmp(out, "quake.example.test") == 0);

    /* net_getdomainname = 1 falls back to numeric address if PTR lookup fails. */
    fake_hostent_result = NULL;
    gethostbyaddr_calls = 0;
    memset(out, 0, sizeof(out));
    assert(UDP_GetNameFromAddr(&addr4, out) == 0);
    assert(gethostbyaddr_calls == 1);
    assert(strcmp(out, "203.0.113.5:26000") == 0);

    /* IPv6 never invokes IPv4 gethostbyaddr even with net_getdomainname = 1. */
    fake_hostent_result = &fake_hostent;
    gethostbyaddr_calls = 0;
    memset(out, 0, sizeof(out));
    assert(UDP_GetNameFromAddr(&addr6, out) == 0);
    assert(gethostbyaddr_calls == 0);
    assert(strcmp(out, "[2001:db8::1]:26000") == 0);

    printf("PASS: UDP_GetNameFromAddr honors net_getdomainname (0=skip, 1=lookup+fallback, IPv6=skip)\n");
    return 0;
}
'''

WINS_DISABLE_BLOCK = extract_block(
    wins_src,
    "static void WINS_DisableUdpConnReset (sys_socket_t sock)",
    "sys_socket_t WINIPv4_OpenSocket (int port)",
)
WINS_WRITE_BLOCK = extract_block(
    wins_src,
    "int WINS_Write (sys_socket_t socketid, byte *buf, int len, struct qsockaddr *addr)",
    "//=============================================================================\n\nunsigned short ntohs_v6word",
)

WINSOCK_HARNESS = r'''
#include <winsock2.h>
#include <ws2tcpip.h>
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef unsigned char byte;
typedef SOCKET sys_socket_t;
#define SOCKETERRNO WSAGetLastError()
#define NET_EWOULDBLOCK WSAEWOULDBLOCK
#define NET_ENOBUFS WSAENOBUFS
#define socketerror(x) "wsaerr"

struct qsockaddr {
    short qsa_family;
    unsigned char qsa_data[62];
};

static int last_sendto_addrlen = -1;
static int real_sendto_wrapper(SOCKET s, const char *buf, int len, int flags,
                               const struct sockaddr *to, int tolen) {
    last_sendto_addrlen = tolen;
    return sendto(s, buf, len, flags, to, tolen);
}
#define sendto real_sendto_wrapper

static void Con_SafePrintf(const char *fmt, ...) { (void)fmt; }
static void Con_DPrintf(const char *fmt, ...) { (void)fmt; }
''' + WINS_DISABLE_BLOCK + "\n" + WINS_WRITE_BLOCK + r'''
#undef sendto

int main(void) {
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    SOCKET rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(rx != INVALID_SOCKET && tx != INVALID_SOCKET);
    WINS_DisableUdpConnReset(rx);
    WINS_DisableUdpConnReset(tx);

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0;
    assert(bind(rx, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) == 0);

    DWORD rcv_timeout_ms = 1000;
    assert(setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rcv_timeout_ms, sizeof(rcv_timeout_ms)) == 0);

    int namelen = (int)sizeof(bind_addr);
    assert(getsockname(rx, (struct sockaddr *)&bind_addr, &namelen) == 0);

    struct qsockaddr dst;
    memset(&dst, 0xaa, sizeof(dst));
    memcpy(&dst, &bind_addr, sizeof(bind_addr));

    const byte msg[] = "wtfast-ok";
    int sent = WINS_Write(tx, (byte *)msg, (int)sizeof(msg), &dst);
    if (sent != (int)sizeof(msg)) {
        fprintf(stderr, "WINS_Write returned %d (WSA err=%d)\n", sent, WSAGetLastError());
        return 1;
    }
    assert(last_sendto_addrlen == (int)sizeof(struct sockaddr_in));

    char buf[64] = {0};
    struct sockaddr_in from;
    int fromlen = (int)sizeof(from);
    int recvd = recvfrom(rx, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
    if (recvd != (int)sizeof(msg) || memcmp(buf, msg, sizeof(msg)) != 0) {
        fprintf(stderr, "recvfrom returned %d (WSA err=%d)\n", recvd, WSAGetLastError());
        return 1;
    }

    /* Also test IPv6 addrlen dispatch if IPPROTO_IPV6 is defined. */
#ifdef IPPROTO_IPV6
    {
        struct qsockaddr dst6;
        memset(&dst6, 0, sizeof(dst6));
        dst6.qsa_family = AF_INET6;
        last_sendto_addrlen = -1;
        /* Call on IPv4 socket just to verify WINS_Write passes sizeof(sockaddr_in6) to sendto. */
        (void)WINS_Write(tx, (byte *)msg, (int)sizeof(msg), &dst6);
        assert(last_sendto_addrlen == (int)sizeof(struct sockaddr_in6));
    }
#endif

    /* Also test SIO_UDP_CONNRESET: sending to a closed loopback port must not cause WSAECONNRESET. */
    {
        SOCKET unused = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        struct sockaddr_in closed_addr;
        memset(&closed_addr, 0, sizeof(closed_addr));
        closed_addr.sin_family = AF_INET;
        closed_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        closed_addr.sin_port = 0;
        assert(bind(unused, (struct sockaddr *)&closed_addr, sizeof(closed_addr)) == 0);
        int clen = (int)sizeof(closed_addr);
        assert(getsockname(unused, (struct sockaddr *)&closed_addr, &clen) == 0);
        closesocket(unused);

        u_long nb = 1;
        assert(ioctlsocket(tx, FIONBIO, &nb) == 0);
        memset(&dst, 0, sizeof(dst));
        memcpy(&dst, &closed_addr, sizeof(closed_addr));
        assert(WINS_Write(tx, (byte *)msg, (int)sizeof(msg), &dst) == (int)sizeof(msg));
        Sleep(20);
        int r = recvfrom(tx, buf, sizeof(buf), 0, NULL, NULL);
        assert(r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    }

    /* Unknown address family is rejected cleanly without calling sendto. */
    last_sendto_addrlen = -1;
    memset(&dst, 0, sizeof(dst));
    assert(WINS_Write(tx, (byte *)msg, (int)sizeof(msg), &dst) == -1);
    assert(last_sendto_addrlen == -1);

    closesocket(rx);
    closesocket(tx);
    WSACleanup();
    printf("PASS: Winsock loopback sendto exact addrlen (%d bytes) + SIO_UDP_CONNRESET\n",
           (int)sizeof(struct sockaddr_in));
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-connect-retry-") as tmp:
    src_path = Path(tmp) / "test_connect_retry.c"
    exe_path = Path(tmp) / ("test_connect_retry.exe" if os.name == "nt" else "test_connect_retry")
    src_path.write_text(HARNESS, encoding="utf-8")
    cc = os.environ.get("CC", "gcc")
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", str(src_path), "-o", str(exe_path)], check=True)
    subprocess.run([str(exe_path)], check=True)

    udp_src_path = Path(tmp) / "test_udp_getname.c"
    udp_exe_path = Path(tmp) / ("test_udp_getname.exe" if os.name == "nt" else "test_udp_getname")
    udp_src_path.write_text(UDP_GETNAME_HARNESS, encoding="utf-8")
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", str(udp_src_path), "-o", str(udp_exe_path)], check=True)
    subprocess.run([str(udp_exe_path)], check=True)

    if os.name == "nt":
        ws_src = Path(tmp) / "test_winsock_write.c"
        ws_exe = Path(tmp) / "test_winsock_write.exe"
        ws_src.write_text(WINSOCK_HARNESS, encoding="utf-8")
        subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", str(ws_src), "-lws2_32", "-o", str(ws_exe)], check=True)
        subprocess.run([str(ws_exe)], check=True)
