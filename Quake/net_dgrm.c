/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2010-2014 QuakeSpasm developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

// This is enables a simple IP banning mechanism
#define BAN_TEST

#include "q_stdinc.h"
#include "arch_def.h"
#include "net_sys.h"
#ifdef _WIN32
#include "wsaerror.h"
#endif
#include "quakedef.h"
#include "net_defs.h"
#include "ice/ice_quake.h"
#include "net_dgrm.h"

// these two macros are to make the code more readable
#define sfunc	net_landrivers[sock->landriver]
#define dfunc	net_landrivers[net_landriverlevel]

static int net_landriverlevel;

/* statistic counters */
static int packetsSent = 0;
static int packetsReSent = 0;
static int packetsReceived = 0;
static int receivedDuplicateCount = 0;
static int shortPacketCount = 0;
static int malformedPacketCount = 0;
static int droppedDatagrams;

typedef enum
{
	MALFORMED_PACKET_LENGTH,
	MALFORMED_PACKET_CONTROL_CAPACITY,
	MALFORMED_PACKET_TERMINATOR_HEADROOM
} malformed_packet_reason_t;

typedef struct
{
	qboolean			valid;
	malformed_packet_reason_t	reason;
	unsigned int			first_value;
	unsigned int			second_value;
} malformed_packet_sample_t;

static malformed_packet_sample_t malformedPacketFirst;
static malformed_packet_sample_t malformedPacketLatest;

//cvars controlling dpmaster support:
//our servers might as well claim to be 'FTE-Quake' servers. this means FTE can see us, we can see FTE (when its pretending to be nq).
//we additionally look for 'DarkPlaces-Quake' servers too, because we can, but most of those servers will be using dpp7 and will (safely) not respond to our ccreq_server_info requests.
//we are not visible to DarkPlaces users - dp does not support fitz666 so that's not a viable option, at least by default, feel free to switch the order if you also change sv_protocol back to 15.
cvar_t sv_reportheartbeats = {"sv_reportheartbeats", "0"};
cvar_t sv_heartbeat_interval = {"sv_heartbeat_interval", "110"};
cvar_t sv_public = {"sv_public", NULL};
cvar_t com_protocolname = {"com_protocolname", "FTE-Quake DarkPlaces-Quake"};
cvar_t password = {"password", "", CVAR_SECRET};	//this is super-lame and limited to numbers, so when not numeric we hash it and use that instead. there's no nonces though.
cvar_t cl_portpingprobe_enable = {"cl_portpingprobe_enable", "0", CVAR_ARCHIVE};
cvar_t cl_portpingprobe_probes = {"cl_portpingprobe_probes", "500", CVAR_ARCHIVE};
cvar_t cl_portpingprobe_port_probes = {"cl_portpingprobe_port_probes", "5", CVAR_ARCHIVE};
cvar_t cl_portpingprobe_delay = {"cl_portpingprobe_delay", "0", CVAR_ARCHIVE};
cvar_t net_masters[] =
{
	{"net_master1", ""},
	{"net_master2", ""},
	{"net_master3", ""},
	{"net_master4", ""},
	{"net_masterextra1", "master.frag-net.com:27950"},
	{"net_masterextra2", "dpmaster.deathmask.net:27950"},
	{"net_masterextra3", "master.quakeone.com:27950"},
	{NULL}
};
cvar_t rcon_password = {"rcon_password", "", CVAR_SECRET};
// woods #remotecmd -- when set, rcon only sends the password to this server
static cvar_t rcon_address = {"rcon_address", "", CVAR_PROTECTED};
extern cvar_t net_messagetimeout;
extern cvar_t net_connecttimeout;
extern cvar_t net_connectattempts; // woods #connectretry

typedef struct
{
	unsigned int	length;
	unsigned int	sequence;
	byte	data[MAX_DATAGRAM];
	byte	terminator_spare;
} packet_buffer_t;

#define PACKET_BUFFER_RECV_SIZE offsetof(packet_buffer_t, terminator_spare)
#define PACKET_BUFFER_PARSE_CAPACITY (PACKET_BUFFER_RECV_SIZE + sizeof(((packet_buffer_t *)0)->terminator_spare))

COMPILE_TIME_ASSERT(packet_buffer_wire_size,
	PACKET_BUFFER_RECV_SIZE == NET_DATAGRAMSIZE);
COMPILE_TIME_ASSERT(packet_buffer_parse_capacity,
	PACKET_BUFFER_PARSE_CAPACITY == NET_DATAGRAMSIZE + 1);
COMPILE_TIME_ASSERT(packet_buffer_has_terminator_spare,
	sizeof(packet_buffer_t) > NET_DATAGRAMSIZE);

static packet_buffer_t packetBuffer;

static int myDriverLevel;
static qboolean islistening;

extern qboolean m_return_onerror;
extern char m_return_reason[32];

static double heartbeat_time;	//when this is reached, send a heartbeat to all masters.
static struct heartbeatctx_s {	//thread context used to avoid stalls on dns lookups.
	qboolean working;	//don't really need a barrier, we'll use join to sync before reading the rest.
	void *thread;

	int nummasters;
	struct
	{
		int okay;
		char *name;
	} master[countof(net_masters)];

	size_t numresults;
	struct
	{
		int ldrv;
		char *name;
		struct qsockaddr addr;
	} result[countof(net_masters)*MAX_NET_DRIVERS];
} *heartbeatctx;

#define PORTPINGPROBE_FINALISTS 8
#define PORTPINGPROBE_MAX_PORT_PROBES 5
#define PORTPINGPROBE_ENDPOINT_PROBES 3
#define PORTPINGPROBE_TIMEOUT_MIN 0.20
#define PORTPINGPROBE_TIMEOUT_MAX 1.0
#define PORTPINGPROBE_SELECT_SLICE 0.05
#define PORTPINGPROBE_MAX_CONCURRENT 16
#define PORTPINGPROBE_MIN_CONCURRENT 4
#define PORTPINGPROBE_MIN_SEND_INTERVAL 0.010
#define PORTPINGPROBE_MAX_BACKOFF_INTERVAL 0.100
#define PORTPINGPROBE_PROTOCOL_STAGGER 0.030
#define PORTPINGPROBE_CONSECUTIVE_TIMEOUT_CUTOFF 20
#define PORTPINGPROBE_BIND_RETRIES 8
#define PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES 8
#define PORTPINGPROBE_DISCOVERY_LOCAL_SEND_RETRIES 3
#define PORTPINGPROBE_DISCOVERY_MAX_CONSECUTIVE_SEND_FAILS 16
#define PORTPINGPROBE_MIN_RECONNECT_GAIN 0.003
#define PORTPINGPROBE_MAX_JITTER_REGRESSION 0.005
#define PORTPINGPROBE_PAIRED_PROBES 12
#define PORTPINGPROBE_PAIRED_MIN_BOTH 8
#define PORTPINGPROBE_PAIRED_MIN_CAND_REPLIES 10
#define PORTPINGPROBE_PAIRED_GAP_MIN 0.055
#define PORTPINGPROBE_PAIRED_GAP_SPAN_MS 61
#define PORTPINGPROBE_PAIRED_MAX_CANDIDATES 2
#define PORTPINGPROBE_PAIRED_WILCOXON_Z 2.2
#define PORTPINGPROBE_PAIRED_MEDIAN_MIN 0.0015
#define PORTPINGPROBE_SUSTAINED_LOSS_PCT 10
#define PORTPINGPROBE_SUSTAINED_LOSS_SAMPLES 20
#define PORTPINGPROBE_LOG_LINES 64

typedef enum
{
	PORTPINGPROBE_QUERY_NONE = 0,
	PORTPINGPROBE_QUERY_GETINFO,
	PORTPINGPROBE_QUERY_SERVER_INFO
} portpingprobe_query_t;

typedef enum
{
	PORTPINGPROBE_EP_DETECTING = 0,
	PORTPINGPROBE_EP_SAMPLING,
	PORTPINGPROBE_EP_DONE
} portpingprobe_ep_state_t;

typedef struct portpingprobe_candidate_s
{
	int port;
	double discovery_rtt;
	double samples[PORTPINGPROBE_MAX_PORT_PROBES];
	int replies;
	int misses;
	qboolean eliminated;
	double cooldown_until;
	double median_rtt;
	double min_rtt;
	double jitter;
	sys_socket_t socket;
} portpingprobe_candidate_t;

typedef struct portpingprobe_endpoint_s
{
	int landriver;
	struct qsockaddr addr;
	portpingprobe_query_t query;
	qboolean supports_challenge;
	portpingprobe_ep_state_t state;
	sys_socket_t socket;
	double detect_started;
	double detect_getinfo_sent;
	double detect_serverinfo_sent;
	double detect_rtt;
	qboolean getinfo_sent;
	qboolean serverinfo_sent;
	int detect_local_retries;
	double detect_next_retry;
	int sample_index;
	qboolean sample_inflight;
	char sample_challenge[24];
	double sample_started;
	int sample_local_retries;
	double sample_sent;
	double sample_deadline;
	double next_send_time;
	double samples[PORTPINGPROBE_ENDPOINT_PROBES];
	int replies;
	double median_rtt;
	double jitter;
} portpingprobe_endpoint_t;

typedef struct portpingprobe_inflight_s
{
	int candidate_index;
	char challenge[24];
	double sent_time;
	double deadline;
} portpingprobe_inflight_t;

typedef struct portpingprobe_confirmed_s
{
	int port;
	double discovery_rtt;
	double median_rtt;
	double min_rtt;
	double jitter;
	int replies;
	double score;
	sys_socket_t socket;
} portpingprobe_confirmed_t;

typedef struct portpingprobe_paired_s
{
	qboolean active;
	int cand_index;
	int candidates_tried;
	int pair_index;
	qboolean inflight;
	qboolean live_replied;
	qboolean cand_replied;
	qboolean live_send_failed;
	qboolean cand_send_failed;
	int local_retries;
	double sent_time;
	double deadline;
	double next_send_time;
	double cooldown_until;
	double live_rtt;
	double cand_rtt;
	char live_challenge[24];
	char cand_challenge[24];
	int live_replies;
	int cand_replies;
	int both_count;
	double live_samples[PORTPINGPROBE_PAIRED_PROBES];
	double cand_samples[PORTPINGPROBE_PAIRED_PROBES];
	double diff_samples[PORTPINGPROBE_PAIRED_PROBES];
} portpingprobe_paired_t;

typedef struct portpingprobe_log_line_s
{
	qboolean developer_only;
	char text[256];
} portpingprobe_log_line_t;

typedef struct portpingprobe_ctx_s
{
	SDL_Thread *thread;
	int num_probes;
	int port_probes;
	int total_work;
	unsigned long delay_ms;
	int landriver;
	qboolean background;	// re-probing the server we are already connected to
	qboolean worker_aborted;
	uint64_t connect_gen;
	const qsocket_t *origin_netcon;
	int origin_landriver;
	int baseline_landriver;
	struct qsockaddr baseline_target_addr;
	portpingprobe_query_t baseline_query;
	qboolean baseline_supports_challenge;
	double adaptive_timeout;
	portpingprobe_paired_t pairing;
	net_host_kind_t address_kind;
	char connect_addr[NET_NAMELEN];
	char resolve_address[MAX_SERVER_ADDRESS_LEN + 16];
	struct qsockaddr target_addr;
	byte serverinfo_packet[4 + 1 + sizeof("QUAKE") + 1];
	portpingprobe_query_t query;
	qboolean supports_challenge;
	unsigned int probe_token;
	portpingprobe_endpoint_t endpoints[MAX_NET_DRIVERS];
	int enabled_endpoint_count;
	int endpoint_count;
	portpingprobe_candidate_t *candidates;
	unsigned int random_state;
	uint64_t used_ports[65536 / 64];
	int responsive_ports;
	int probed_ports;
	int bind_replacements;
	qboolean discovery_stopped_early;
	double discovery_min_rtt;
	double discovery_p10_rtt;
	double discovery_median_rtt;
	double discovery_p90_rtt;
	int finalist_count;
	portpingprobe_confirmed_t confirmed[PORTPINGPROBE_FINALISTS];
	int confirmed_count;
	int best_port;
	double best_rtt;
	double best_min_rtt;
	double best_jitter;
	int best_replies;
	sys_socket_t best_socket;
	qboolean log_debug;
	unsigned int log_count;
	unsigned int log_dropped;
	portpingprobe_log_line_t log[PORTPINGPROBE_LOG_LINES];
} portpingprobe_ctx_t;

static const byte portpingprobe_getinfo_packet[] = {0xFF, 0xFF, 0xFF, 0xFF, 'g', 'e', 't', 'i', 'n', 'f', 'o', '\n'};

static portpingprobe_ctx_t *portpingprobe_ctx = NULL;
static uint64_t portpingprobe_conn_gen = 0;
static SDL_AtomicInt portpingprobe_status = {PORTPINGPROBE_IDLE};
static SDL_AtomicInt portpingprobe_abort_requested = {0};
static SDL_AtomicInt portpingprobe_worker_running = {0};
static SDL_AtomicInt portpingprobe_progress = {0};
static qboolean portpingprobe_abort_quiet = false;
static int net_probe_clientport = 0;
static int net_probe_clientlandriver = -1;
static sys_socket_t net_probe_clientsocket = INVALID_SOCKET;
static qboolean net_probe_clienthas_target = false;
static qboolean net_probe_clientresolvefailed = false;
static char net_probe_clientresolveaddress[NET_NAMELEN];
static struct qsockaddr net_probe_clienttarget;

static struct
{
	qboolean valid;
	qboolean has_target;
	qboolean resolution_failed;
	char connect_addr[NET_NAMELEN];
	int landriver;
	struct qsockaddr target_addr;
	int best_port;
	double best_rtt;
	double best_jitter;
	int best_replies;
	int port_probes;
	int responsive_ports;
	qboolean has_socket;
	sys_socket_t best_socket;
} portpingprobe_result = {0};
static int portpingprobe_last_percent = -1;
static qboolean portpingprobe_console_inline = false;

static void cl_portpingprobe_enable_completion(cvar_t *var, const char *partial);
static void cl_portpingprobe_probes_completion(cvar_t *var, const char *partial);
static void cl_portpingprobe_port_probes_completion(cvar_t *var, const char *partial);
static void cl_portpingprobe_delay_completion(cvar_t *var, const char *partial);
static void cl_portpingprobe_enable_changed(cvar_t *var);
static void cl_portpingprobe_probes_changed(cvar_t *var);
static void cl_portpingprobe_port_probes_changed(cvar_t *var);
static void cl_portpingprobe_delay_changed(cvar_t *var);
static int NET_PortPingProbeWorker(void *data);
static void NET_PortPingProbe_ClearResult(void);
static void NET_PortPingProbe_ClearPendingSocket(void);
static void NET_PortPingProbe_FreeContext(portpingprobe_ctx_t *ctx);
static void NET_PortPingProbeDrainSocket(int landriver, sys_socket_t sock);
static void NET_PortPingProbe_Shutdown(void);
static void Datagram_ConnectResolverShutdown(void);


static char *StrAddr (struct qsockaddr *addr)
{
	static char buf[34];
	byte *p = (byte *)addr;
	int n;

	for (n = 0; n < 16; n++)
		sprintf (buf + n * 2, "%02x", *p++);
	return buf;
}

static void Datagram_LogDroppedDatagrams(qsocket_t *sock, unsigned int count) // woods #droplog
{
	Con_DPrintf("Dropped %u datagram(s) for %s (map total: %u, connected total: %u)\n",
		count,
		NET_QSocketGetOwnerString(sock),
		NET_QSocketGetUnreliableReceiveMapDrops(sock),
		NET_QSocketGetUnreliableReceiveTotalDrops(sock));
}

static void cl_portpingprobe_enable_completion(cvar_t *var, const char *partial)
{
	Con_AddToTabList("0", partial, "disabled", NULL);
	Con_AddToTabList("1", partial, "connect, probe, reconnect", NULL);
	Con_AddToTabList("2", partial, "probe before connecting", NULL);
}

static void cl_portpingprobe_probes_completion(cvar_t *var, const char *partial)
{
	Con_AddToTabList("50", partial, "fast test", NULL);
	Con_AddToTabList("100", partial, "light probe", NULL);
	Con_AddToTabList("200", partial, "balanced", NULL);
	Con_AddToTabList("500", partial, "default", NULL);
	Con_AddToTabList("1000", partial, "max", NULL);
}

static void cl_portpingprobe_port_probes_completion(cvar_t *var, const char *partial)
{
	Con_AddToTabList("1", partial, "fastest", NULL);
	Con_AddToTabList("3", partial, "balanced", NULL);
	Con_AddToTabList("5", partial, "most reliable", NULL);
}

static void cl_portpingprobe_delay_completion(cvar_t *var, const char *partial)
{
	Con_AddToTabList("0", partial, "default (10 ms min in discovery)", NULL);
	Con_AddToTabList("10", partial, "10 ms", NULL);
	Con_AddToTabList("25", partial, "25 ms", NULL);
	Con_AddToTabList("50", partial, "50 ms", NULL);
	Con_AddToTabList("100", partial, "100 ms", NULL);
	Con_AddToTabList("250", partial, "250 ms", NULL);
}

static void cl_portpingprobe_probes_changed(cvar_t *var)
{
	const int clamped = CLAMP(1, (int)var->value, 1000);

	if ((int)var->value == clamped)
		return;

	Con_Printf("cl_portpingprobe_probes must be between 1 and 1000\n");
	Cvar_SetValueQuick(var, (float)clamped);
}

static void cl_portpingprobe_port_probes_changed(cvar_t *var)
{
	const int clamped = CLAMP(1, (int)var->value, PORTPINGPROBE_MAX_PORT_PROBES);

	if ((int)var->value == clamped)
		return;

	Con_Printf("cl_portpingprobe_port_probes must be between 1 and %d\n", PORTPINGPROBE_MAX_PORT_PROBES);
	Cvar_SetValueQuick(var, (float)clamped);
}

static void cl_portpingprobe_delay_changed(cvar_t *var)
{
	if (var->value >= 0)
		return;

	Con_Printf("cl_portpingprobe_delay must be >= 0\n");
	Cvar_SetValueQuick(var, 0);
}

static void cl_portpingprobe_enable_changed(cvar_t *var)
{
	portpingprobe_status_t status;
	const int clamped = CLAMP(0, (int)var->value, 2);

	if (var->value != (float)clamped)
	{
		Con_Printf("cl_portpingprobe_enable must be 0, 1, or 2\n");
		Cvar_SetValueQuick(var, (float)clamped);
		return;
	}

	if (var->value != 0)
		return;

	NET_PortPingProbe_RequestAbort();
	status = NET_PortPingProbe_GetStatus();
	if (status == PORTPINGPROBE_COMPLETED || status == PORTPINGPROBE_IDLE)
	{
		NET_PortPingProbe_ClearResult();
		NET_PortPingProbe_ClearPendingSocket();
		net_probe_clientport = 0;
		portpingprobe_last_percent = -1;
		portpingprobe_console_inline = false;
		SDL_SetAtomicInt(&portpingprobe_progress, 0);
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	}
}

qboolean NET_PortPingProbe_IsEnabled(void)
{
	return cl_portpingprobe_enable.value != 0;
}

int NET_PortPingProbe_GetMode(void)
{
	return CLAMP(0, (int)cl_portpingprobe_enable.value, 2);
}

portpingprobe_status_t NET_PortPingProbe_GetStatus(void)
{
	return (portpingprobe_status_t)SDL_GetAtomicInt(&portpingprobe_status);
}

int NET_PortPingProbe_GetProgress(void)
{
	int progress_count;

	if (NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED)
		return 100;
	if (NET_PortPingProbe_GetStatus() != PORTPINGPROBE_PROBING || !portpingprobe_ctx || portpingprobe_ctx->total_work <= 0)
		return 0;

	progress_count = SDL_GetAtomicInt(&portpingprobe_progress);
	return CLAMP(0, (progress_count * 100) / portpingprobe_ctx->total_work, 100);
}

void NET_PortPingProbe_NotifyConnectionChanged(void)
{
	portpingprobe_conn_gen++;
}

void NET_PortPingProbe_RequestAbort(void)
{
	portpingprobe_status_t status = NET_PortPingProbe_GetStatus();

	if (status == PORTPINGPROBE_IDLE)
		return;
	if (status == PORTPINGPROBE_COMPLETED && !portpingprobe_ctx)
		return;

	portpingprobe_abort_quiet = false;
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 1);
	SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_ABORT);
}

void NET_PortPingProbe_RequestAbortQuietly(void)
{
	NET_PortPingProbe_RequestAbort();
	portpingprobe_abort_quiet = true;
}

static void NET_PortPingProbe_ClearResult(void)
{
	if (portpingprobe_result.has_socket &&
		portpingprobe_result.best_socket != INVALID_SOCKET &&
		portpingprobe_result.landriver >= 0 &&
		portpingprobe_result.landriver < net_numlandrivers)
	{
		net_landrivers[portpingprobe_result.landriver].Close_Socket(portpingprobe_result.best_socket);
	}

	portpingprobe_result.valid = false;
	portpingprobe_result.has_target = false;
	portpingprobe_result.resolution_failed = false;
	portpingprobe_result.has_socket = false;
	portpingprobe_result.connect_addr[0] = '\0';
	portpingprobe_result.landriver = -1;
	memset(&portpingprobe_result.target_addr, 0, sizeof(portpingprobe_result.target_addr));
	portpingprobe_result.best_port = 0;
	portpingprobe_result.best_rtt = 0;
	portpingprobe_result.best_jitter = 0;
	portpingprobe_result.best_replies = 0;
	portpingprobe_result.port_probes = 0;
	portpingprobe_result.responsive_ports = 0;
	portpingprobe_result.best_socket = INVALID_SOCKET;
}

static void NET_PortPingProbe_ClearPendingSocket(void)
{
	if (net_probe_clientsocket != INVALID_SOCKET &&
		net_probe_clientlandriver >= 0 &&
		net_probe_clientlandriver < net_numlandrivers)
	{
		net_landrivers[net_probe_clientlandriver].Close_Socket(net_probe_clientsocket);
	}

	net_probe_clientsocket = INVALID_SOCKET;
	net_probe_clientlandriver = -1;
	net_probe_clientport = 0;
	net_probe_clienthas_target = false;
	net_probe_clientresolvefailed = false;
	net_probe_clientresolveaddress[0] = '\0';
	memset(&net_probe_clienttarget, 0, sizeof(net_probe_clienttarget));
}

static qboolean NET_PortPingProbe_TakeResolutionFailure(const char *connect_addr)
{
	qboolean failed = net_probe_clientresolvefailed && connect_addr &&
		q_strcasecmp(connect_addr, net_probe_clientresolveaddress) == 0;

	net_probe_clientresolvefailed = false;
	net_probe_clientresolveaddress[0] = '\0';
	return failed;
}

static qboolean NET_PortPingProbe_GetPendingTarget(int *landriver, struct qsockaddr *target)
{
	if (!net_probe_clienthas_target || net_probe_clientlandriver < 0 ||
		net_probe_clientlandriver >= net_numlandrivers)
		return false;

	if (landriver)
		*landriver = net_probe_clientlandriver;
	if (target)
		*target = net_probe_clienttarget;
	return true;
}

static sys_socket_t NET_PortPingProbe_TakePendingSocket(int landriver, int *source_port)
{
	sys_socket_t sock = INVALID_SOCKET;

	if (source_port)
		*source_port = 0;
	if (landriver != net_probe_clientlandriver)
		return INVALID_SOCKET;

	if (source_port)
		*source_port = net_probe_clientport;
	sock = net_probe_clientsocket;
	net_probe_clientsocket = INVALID_SOCKET;
	net_probe_clientlandriver = -1;
	net_probe_clientport = 0;
	if (sock != INVALID_SOCKET)
		NET_PortPingProbeDrainSocket(landriver, sock);
	return sock;
}

static void NET_PortPingProbe_FreeContext(portpingprobe_ctx_t *ctx)
{
	int i;

	if (!ctx)
		return;

	if (ctx->landriver >= 0 && ctx->landriver < net_numlandrivers)
	{
		if (ctx->best_socket != INVALID_SOCKET)
		{
			net_landrivers[ctx->landriver].Close_Socket(ctx->best_socket);
			ctx->best_socket = INVALID_SOCKET;
		}
		for (i = 0; i < ctx->confirmed_count; i++)
		{
			if (ctx->confirmed[i].socket != INVALID_SOCKET)
			{
				net_landrivers[ctx->landriver].Close_Socket(ctx->confirmed[i].socket);
				ctx->confirmed[i].socket = INVALID_SOCKET;
			}
		}
	}
	if (ctx->candidates)
	{
		Z_Free(ctx->candidates);
		ctx->candidates = NULL;
	}
	Z_Free(ctx);
}

qboolean NET_PortPingProbe_ConsumeCompleted(const char *connect_addr)
{
	if (NET_PortPingProbe_GetStatus() != PORTPINGPROBE_COMPLETED)
		return false;

	if (!connect_addr || !connect_addr[0] || !portpingprobe_result.valid)
	{
		NET_PortPingProbe_ClearResult();
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
		return false;
	}

	if (q_strcasecmp(connect_addr, portpingprobe_result.connect_addr))
	{
		/* Do not synchronously resolve an alternate spelling just to reuse an
		 * optimization result. Starting a fresh asynchronous probe is cheaper
		 * than risking a main-thread DNS stall here. */
		NET_PortPingProbe_ClearResult();
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
		return false;
	}

	NET_PortPingProbe_ClearPendingSocket();
	net_probe_clientport = portpingprobe_result.best_port > 0 ? portpingprobe_result.best_port : 0;
	net_probe_clientlandriver = portpingprobe_result.landriver;
	net_probe_clienthas_target = portpingprobe_result.has_target;
	net_probe_clientresolvefailed = portpingprobe_result.resolution_failed;
	if (portpingprobe_result.resolution_failed)
		q_strlcpy(net_probe_clientresolveaddress, portpingprobe_result.connect_addr,
			sizeof(net_probe_clientresolveaddress));
	if (portpingprobe_result.has_target)
		net_probe_clienttarget = portpingprobe_result.target_addr;
	if (portpingprobe_result.has_socket)
	{
		net_probe_clientsocket = portpingprobe_result.best_socket;
		portpingprobe_result.has_socket = false;
		portpingprobe_result.best_socket = INVALID_SOCKET;
	}
	NET_PortPingProbe_ClearResult();
	SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	return true;
}

static double NET_PortPingProbeTime(void)
{
	return SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
}

static qboolean NET_PortPingProbeLandriverMatchesHostKind(const net_landriver_t *ldrv,
	net_host_kind_t kind)
{
	if (!ldrv || kind == NET_HOST_DNS)
		return true;

	if (ldrv->address_family == NET_HOST_IPV4 || ldrv->address_family == NET_HOST_IPV6)
		return ldrv->address_family == kind;

	return true;
}

static void NET_PortPingProbeSleepInterruptible(unsigned long total_ms)
{
	double deadline;

	if (total_ms == 0)
		return;

	deadline = NET_PortPingProbeTime() + total_ms / 1000.0;
	while (!SDL_GetAtomicInt(&portpingprobe_abort_requested))
	{
		double remaining = deadline - NET_PortPingProbeTime();
		unsigned long slice_ms;

		if (remaining <= 0.0)
			break;
		slice_ms = (unsigned long)(remaining * 1000.0);
		Sys_Sleep(CLAMP(1UL, slice_ms, 50UL));
	}
}

static void NET_PortPingProbeWaitUntilInterruptible(double target_time)
{
	while (!SDL_GetAtomicInt(&portpingprobe_abort_requested))
	{
		double remaining = target_time - NET_PortPingProbeTime();
		unsigned long slice_ms;

		if (remaining <= 0.0)
			break;
		slice_ms = (unsigned long)(remaining * 1000.0);
		Sys_Sleep(CLAMP(1UL, slice_ms, 50UL));
	}
}

static sys_socket_t NET_PortPingProbeOpenSocket(int landriver, int port)
{
	if (landriver < 0 || landriver >= net_numlandrivers)
		return INVALID_SOCKET;
	if (net_landrivers[landriver].Open_ProbeSocket)
		return net_landrivers[landriver].Open_ProbeSocket(port);
	return net_landrivers[landriver].Open_Socket(port);
}

static void NET_PortPingProbeMarkPortUsed(portpingprobe_ctx_t *ctx, int port)
{
	if (!ctx || port < 0 || port > 65535)
		return;
	ctx->used_ports[port >> 6] |= ((uint64_t)1 << (port & 63));
}

static qboolean NET_PortPingProbeIsPortUsed(const portpingprobe_ctx_t *ctx, int port)
{
	if (!ctx || port < 0 || port > 65535)
		return true;
	return (ctx->used_ports[port >> 6] & ((uint64_t)1 << (port & 63))) != 0;
}

static int NET_PortPingProbePickPort(portpingprobe_ctx_t *ctx)
{
	int attempt;

	for (attempt = 0; attempt < 128; attempt++)
	{
		int candidate_port;
		ctx->random_state = ctx->random_state * 1664525u + 1013904223u;
		candidate_port = 1024 + (int)(ctx->random_state % 64512u);
		if (!NET_PortPingProbeIsPortUsed(ctx, candidate_port))
		{
			NET_PortPingProbeMarkPortUsed(ctx, candidate_port);
			return candidate_port;
		}
	}

	/* Linear fallback if random space is heavily marked. */
	for (attempt = 0; attempt < 64512; attempt++)
	{
		int candidate_port = 1024 + ((int)(ctx->random_state + (unsigned int)attempt) % 64512);
		if (!NET_PortPingProbeIsPortUsed(ctx, candidate_port))
		{
			NET_PortPingProbeMarkPortUsed(ctx, candidate_port);
			return candidate_port;
		}
	}

	return 0;
}

static int NET_PortPingProbeBuildPacket(const portpingprobe_ctx_t *ctx,
	portpingprobe_query_t query, const char *challenge,
	byte *outbuf, size_t outsize)
{
	if (query == PORTPINGPROBE_QUERY_GETINFO)
	{
		if (challenge && challenge[0])
		{
			int written;
			if (outsize < 4 + 9 + strlen(challenge) + 2)
				return 0;
			outbuf[0] = 0xFF;
			outbuf[1] = 0xFF;
			outbuf[2] = 0xFF;
			outbuf[3] = 0xFF;
			written = q_snprintf((char *)outbuf + 4, outsize - 4, "getinfo %s\n", challenge);
			if (written <= 0 || (size_t)(4 + written) >= outsize)
				return 0;
			return 4 + written;
		}
		if (outsize < sizeof(portpingprobe_getinfo_packet))
			return 0;
		memcpy(outbuf, portpingprobe_getinfo_packet, sizeof(portpingprobe_getinfo_packet));
		return (int)sizeof(portpingprobe_getinfo_packet);
	}
	if (query == PORTPINGPROBE_QUERY_SERVER_INFO)
	{
		if (!ctx || outsize < sizeof(ctx->serverinfo_packet))
			return 0;
		memcpy(outbuf, ctx->serverinfo_packet, sizeof(ctx->serverinfo_packet));
		return (int)sizeof(ctx->serverinfo_packet);
	}
	return 0;
}

static qboolean NET_PortPingProbeResponseHasChallenge(const byte *data, int length,
	const char *challenge)
{
	static const char key[] = "\\challenge\\";
	const size_t prefix_len = 4 + sizeof("infoResponse\n") - 1;
	const size_t key_len = sizeof(key) - 1;
	size_t challenge_len;
	size_t pos;

	if (!data || !challenge || !challenge[0] || length <= (int)prefix_len)
		return false;

	challenge_len = strlen(challenge);
	if ((size_t)length < prefix_len + key_len + challenge_len)
		return false;

	for (pos = prefix_len; pos + key_len + challenge_len <= (size_t)length; pos++)
	{
		if (!memcmp(data + pos, key, key_len) &&
			!memcmp(data + pos + key_len, challenge, challenge_len))
		{
			size_t end = pos + key_len + challenge_len;
			if (end == (size_t)length ||
				data[end] == '\\' || data[end] == '\n' ||
				data[end] == '\r' || data[end] == '\0')
				return true;
		}
	}

	return false;
}

static qboolean NET_PortPingProbeReplyValid(int landriver, const struct qsockaddr *target_addr,
	const struct qsockaddr *recvaddr, const byte *data, int length,
	portpingprobe_query_t query, const char *expected_challenge)
{
	int control;

	if (landriver < 0 || landriver >= net_numlandrivers ||
		!target_addr || !recvaddr || !data || length < 5)
		return false;
	if (net_landrivers[landriver].AddrCompare((struct qsockaddr *)recvaddr,
		(struct qsockaddr *)target_addr) != 0)
		return false;

	if (query == PORTPINGPROBE_QUERY_GETINFO)
	{
		static const byte header[] = {0xff, 0xff, 0xff, 0xff};
		static const char response[] = "infoResponse\n";

		if (length < (int)(sizeof(header) + sizeof(response) - 1) ||
			memcmp(data, header, sizeof(header)) ||
			memcmp(data + sizeof(header), response, sizeof(response) - 1))
			return false;
		if (expected_challenge && expected_challenge[0])
			return NET_PortPingProbeResponseHasChallenge(data, length, expected_challenge);
		return true;
	}

	if (query != PORTPINGPROBE_QUERY_SERVER_INFO)
		return false;

	memcpy(&control, data, sizeof(control));
	control = BigLong(control);
	return (control & (~NETFLAG_LENGTH_MASK)) == (int)NETFLAG_CTL &&
		(control & NETFLAG_LENGTH_MASK) == length && data[4] == CCREP_SERVER_INFO;
}

static void NET_PortPingProbeDrainSocket(int landriver, sys_socket_t sock)
{
	struct qsockaddr recvaddr;
	byte recvbuf[2048];
	net_landriver_t *ldrv;

	if (sock == INVALID_SOCKET || landriver < 0 || landriver >= net_numlandrivers)
		return;
	ldrv = &net_landrivers[landriver];
	while (ldrv->Read(sock, recvbuf, sizeof(recvbuf), &recvaddr) > 0)
		;
}

static double NET_PortPingProbeAdaptiveTimeout(double baseline_rtt, double baseline_jitter)
{
	if (baseline_rtt <= 0.0)
		return PORTPINGPROBE_TIMEOUT_MAX;
	return CLAMP(PORTPINGPROBE_TIMEOUT_MIN,
		baseline_rtt * 3.0 + baseline_jitter * 4.0 + 0.10,
		PORTPINGPROBE_TIMEOUT_MAX);
}

static double NET_PortPingProbeSocket(const portpingprobe_ctx_t *ctx, sys_socket_t sock,
	portpingprobe_query_t query, const char *send_challenge, qboolean expect_challenge,
	double probe_timeout, qboolean drain_before_send, double *out_sent_time,
	qboolean *out_send_failed)
{
	net_landriver_t *ldrv;
	struct qsockaddr recvaddr;
	byte recvbuf[2048];
	byte packet[64];
	int packet_size;
	double start_time;
	int written;

	if (out_sent_time)
		*out_sent_time = 0.0;
	if (out_send_failed)
		*out_send_failed = false;

	if (!ctx || sock == INVALID_SOCKET)
		return -1;

	ldrv = &net_landrivers[ctx->landriver];
	packet_size = NET_PortPingProbeBuildPacket(ctx, query, send_challenge, packet, sizeof(packet));
	if (packet_size <= 0)
		return -1;

	if (drain_before_send)
		NET_PortPingProbeDrainSocket(ctx->landriver, sock);

	start_time = NET_PortPingProbeTime();
	written = ldrv->Write(sock, packet, packet_size, (struct qsockaddr *)&ctx->target_addr);
	if (written == 0 && !SDL_GetAtomicInt(&portpingprobe_abort_requested))
	{
		/* Transient local send buffer pressure (EWOULDBLOCK / ENOBUFS): retry once. */
		NET_PortPingProbeSleepInterruptible(5);
		start_time = NET_PortPingProbeTime();
		written = ldrv->Write(sock, packet, packet_size, (struct qsockaddr *)&ctx->target_addr);
	}
	if (written != packet_size)
	{
		if (out_send_failed)
			*out_send_failed = true;
		return -1;
	}
	if (out_sent_time)
		*out_sent_time = start_time;

	for (;;)
	{
		double now = NET_PortPingProbeTime();
		double remaining = probe_timeout - (now - start_time);
		double wait_time;
		fd_set readfds;
		struct timeval timeout;
		int selected;
		int ret;

		if (SDL_GetAtomicInt(&portpingprobe_abort_requested) || remaining <= 0)
			return -1;

		wait_time = q_min(remaining, PORTPINGPROBE_SELECT_SLICE);
		timeout.tv_sec = (long)wait_time;
		timeout.tv_usec = (long)((wait_time - timeout.tv_sec) * 1000000.0);
		if (timeout.tv_sec == 0 && timeout.tv_usec <= 0)
			timeout.tv_usec = 1;

		FD_ZERO(&readfds);
#ifndef _WIN32
		if (sock >= FD_SETSIZE)
			return -1;
#endif
		FD_SET(sock, &readfds);
#ifdef _WIN32
		selected = selectsocket(0, &readfds, NULL, NULL, &timeout);
#else
		selected = selectsocket((int)(sock + 1), &readfds, NULL, NULL, &timeout);
#endif
		if (selected == SOCKET_ERROR)
		{
			int err = SOCKETERRNO;
#ifdef _WIN32
			if (err == WSAEINTR)
#else
			if (err == EINTR)
#endif
				continue;
			Con_DPrintf("Port ping probe select failed: %s\n", socketerror(err));
			return -1;
		}
		if (selected == 0 || !FD_ISSET(sock, &readfds))
			continue;

		while ((ret = ldrv->Read(sock, recvbuf, sizeof(recvbuf), &recvaddr)) > 0)
		{
			double reply_time = NET_PortPingProbeTime();
			if (NET_PortPingProbeReplyValid(ctx->landriver, &ctx->target_addr,
				&recvaddr, recvbuf, ret, query, expect_challenge ? send_challenge : NULL))
				return reply_time - start_time;
		}
		if (ret < 0)
			return -1;
	}
}

static int NET_PortPingProbeCompareDouble(const void *left, const void *right)
{
	const double a = *(const double *)left;
	const double b = *(const double *)right;
	return a < b ? -1 : a > b ? 1 : 0;
}

static void NET_PortPingProbeCalculateSampleStats(const double *samples, int count,
	double *median_rtt, double *jitter)
{
	double sorted[PORTPINGPROBE_PAIRED_PROBES];
	double deviations[PORTPINGPROBE_PAIRED_PROBES];
	int middle;
	int i;

	if (!samples || count <= 0 || count > (int)countof(sorted) ||
		!median_rtt || !jitter)
		return;

	memcpy(sorted, samples, count * sizeof(sorted[0]));
	qsort(sorted, count, sizeof(sorted[0]), NET_PortPingProbeCompareDouble);
	middle = count / 2;
	*median_rtt = (count & 1)
		? sorted[middle]
		: (sorted[middle - 1] + sorted[middle]) * 0.5;

	for (i = 0; i < count; i++)
		deviations[i] = fabs(samples[i] - *median_rtt);
	qsort(deviations, count, sizeof(deviations[0]), NET_PortPingProbeCompareDouble);
	*jitter = (count & 1)
		? deviations[middle]
		: (deviations[middle - 1] + deviations[middle]) * 0.5;
}

static void NET_PortPingProbeCalculateStats(portpingprobe_candidate_t *candidate)
{
	int i;

	if (!candidate || candidate->replies <= 0)
		return;

	NET_PortPingProbeCalculateSampleStats(candidate->samples, candidate->replies,
		&candidate->median_rtt, &candidate->jitter);
	candidate->min_rtt = candidate->samples[0];
	for (i = 1; i < candidate->replies; i++)
	{
		if (candidate->samples[i] < candidate->min_rtt)
			candidate->min_rtt = candidate->samples[i];
	}
}

static void NET_PortPingProbeComputeDiscoverySpread(portpingprobe_ctx_t *ctx)
{
	double rtts[1000];
	int count = 0;
	int i;

	if (!ctx || !ctx->candidates || ctx->num_probes <= 0)
		return;

	for (i = 0; i < ctx->num_probes && count < (int)countof(rtts); i++)
	{
		if (ctx->candidates[i].discovery_rtt >= 0.0)
			rtts[count++] = ctx->candidates[i].discovery_rtt;
	}

	if (count <= 0)
		return;

	qsort(rtts, count, sizeof(rtts[0]), NET_PortPingProbeCompareDouble);
	ctx->discovery_min_rtt = rtts[0];
	ctx->discovery_p10_rtt = rtts[(count - 1) / 10];
	ctx->discovery_median_rtt = (count & 1)
		? rtts[count / 2]
		: (rtts[count / 2 - 1] + rtts[count / 2]) * 0.5;
	ctx->discovery_p90_rtt = rtts[((count - 1) * 9) / 10];

	Con_DPrintf("Port probe discovery spread (%d/%d responsive%s): min %.2f ms, p10 %.2f ms, median %.2f ms, p90 %.2f ms\n",
		count, ctx->probed_ports,
		ctx->discovery_stopped_early ? ", early stop" : "",
		ctx->discovery_min_rtt * 1000.0,
		ctx->discovery_p10_rtt * 1000.0,
		ctx->discovery_median_rtt * 1000.0,
		ctx->discovery_p90_rtt * 1000.0);
}

static void NET_PortPingProbe_CapturePrint(void *data, const char *text, qboolean developer_only)
{
	portpingprobe_ctx_t *ctx = data;
	portpingprobe_log_line_t *line;

	if (developer_only && !ctx->log_debug)
		return;
	if (ctx->log_count == PORTPINGPROBE_LOG_LINES)
	{
		ctx->log_dropped++;
		return;
	}

	line = &ctx->log[ctx->log_count++];
	line->developer_only = developer_only;
	q_strlcpy(line->text, text, sizeof(line->text));
}

static void NET_PortPingProbe_PrintLog(const portpingprobe_ctx_t *ctx)
{
	unsigned int i;

	for (i = 0; i < ctx->log_count; i++)
	{
		const portpingprobe_log_line_t *line = &ctx->log[i];
		if (line->developer_only)
			Con_DPrintf("%s", line->text);
		else
			Con_SafePrintf("%s", line->text);
	}
	if (ctx->log_dropped)
		Con_SafePrintf("Port ping probe omitted %u log messages\n", ctx->log_dropped);
}

static void NET_PortPingProbeCloseEndpointSocket(portpingprobe_endpoint_t *endpoint)
{
	if (!endpoint || endpoint->socket == INVALID_SOCKET)
		return;
	if (endpoint->landriver >= 0 && endpoint->landriver < net_numlandrivers)
		net_landrivers[endpoint->landriver].Close_Socket(endpoint->socket);
	endpoint->socket = INVALID_SOCKET;
}

static void NET_PortPingProbeFinishEndpoint(portpingprobe_endpoint_t *endpoint, int *progress)
{
	int remaining_samples;

	if (!endpoint || endpoint->state == PORTPINGPROBE_EP_DONE)
		return;

	remaining_samples = PORTPINGPROBE_ENDPOINT_PROBES - endpoint->sample_index;
	if (remaining_samples > 0)
	{
		*progress += remaining_samples;
		SDL_SetAtomicInt(&portpingprobe_progress, *progress);
	}
	endpoint->sample_index = PORTPINGPROBE_ENDPOINT_PROBES;
	endpoint->sample_inflight = false;
	endpoint->state = PORTPINGPROBE_EP_DONE;
	NET_PortPingProbeCloseEndpointSocket(endpoint);
}

static int NET_PortPingProbeSelectEndpoint(portpingprobe_ctx_t *ctx, int *progress)
{
	const double delay_sec = ctx->delay_ms / 1000.0;
	int best_endpoint = -1;
	double best_score = 0.0;
	int i;

	for (i = 0; i < ctx->endpoint_count; i++)
	{
		portpingprobe_endpoint_t *endpoint = &ctx->endpoints[i];
		byte packet[64];
		int packet_size;
		int written;
		double now;

		endpoint->query = PORTPINGPROBE_QUERY_NONE;
		endpoint->supports_challenge = false;
		endpoint->state = PORTPINGPROBE_EP_DETECTING;
		endpoint->getinfo_sent = false;
		endpoint->serverinfo_sent = false;
		endpoint->detect_local_retries = 0;
		endpoint->detect_next_retry = 0.0;
		endpoint->detect_rtt = 0.0;
		endpoint->sample_index = 0;
		endpoint->sample_inflight = false;
		endpoint->sample_challenge[0] = '\0';
		endpoint->sample_started = 0.0;
		endpoint->sample_local_retries = 0;
		endpoint->replies = 0;
		endpoint->socket = NET_PortPingProbeOpenSocket(endpoint->landriver, 0);
		if (endpoint->socket == INVALID_SOCKET)
		{
			NET_PortPingProbeFinishEndpoint(endpoint, progress);
			continue;
		}

		packet_size = NET_PortPingProbeBuildPacket(ctx, PORTPINGPROBE_QUERY_GETINFO,
			"p1", packet, sizeof(packet));
		now = NET_PortPingProbeTime();
		endpoint->detect_started = now;
		endpoint->detect_getinfo_sent = now;
		written = (packet_size > 0)
			? net_landrivers[endpoint->landriver].Write(endpoint->socket,
				packet, packet_size, &endpoint->addr)
			: -1;
		if (written == packet_size)
		{
			endpoint->getinfo_sent = true;
		}
		else if (written == 0)
		{
			endpoint->detect_local_retries = 1;
			endpoint->detect_next_retry = now + 0.010;
		}
		else
		{
			NET_PortPingProbeFinishEndpoint(endpoint, progress);
		}
	}

	for (;;)
	{
		double now = NET_PortPingProbeTime();
		double wait_time = PORTPINGPROBE_SELECT_SLICE;
		fd_set readfds;
		int active_endpoints = 0;
		int waiting_sockets = 0;
#ifndef _WIN32
		sys_socket_t maxfd = 0;
#endif

		if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
			return -1;

		FD_ZERO(&readfds);

		for (i = 0; i < ctx->endpoint_count; i++)
		{
			portpingprobe_endpoint_t *endpoint = &ctx->endpoints[i];
			net_landriver_t *ldrv;

			if (endpoint->state == PORTPINGPROBE_EP_DONE)
				continue;

			ldrv = &net_landrivers[endpoint->landriver];
			if (endpoint->state == PORTPINGPROBE_EP_DETECTING)
			{
				double elapsed = now - endpoint->detect_started;

				if (!endpoint->getinfo_sent)
				{
					if (elapsed >= PORTPINGPROBE_TIMEOUT_MAX ||
						endpoint->detect_local_retries > PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES)
					{
						NET_PortPingProbeFinishEndpoint(endpoint, progress);
						continue;
					}
					if (now >= endpoint->detect_next_retry)
					{
						byte packet[64];
						int packet_size = NET_PortPingProbeBuildPacket(ctx,
							PORTPINGPROBE_QUERY_GETINFO, "p1", packet, sizeof(packet));
						int written = (packet_size > 0)
							? ldrv->Write(endpoint->socket, packet, packet_size, &endpoint->addr)
							: -1;
						if (written == packet_size)
						{
							endpoint->getinfo_sent = true;
							endpoint->detect_getinfo_sent = now;
						}
						else if (written == 0)
						{
							endpoint->detect_local_retries++;
							endpoint->detect_next_retry = now + 0.010;
							if (endpoint->detect_local_retries > PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES)
							{
								NET_PortPingProbeFinishEndpoint(endpoint, progress);
								continue;
							}
						}
						else
						{
							NET_PortPingProbeFinishEndpoint(endpoint, progress);
							continue;
						}
					}
					if (!endpoint->getinfo_sent)
						wait_time = q_min(wait_time, q_max(0.0, endpoint->detect_next_retry - now));
				}

				if (!endpoint->serverinfo_sent && elapsed >= PORTPINGPROBE_PROTOCOL_STAGGER &&
					now >= endpoint->detect_next_retry)
				{
					int written = ldrv->Write(endpoint->socket, ctx->serverinfo_packet,
						sizeof(ctx->serverinfo_packet), &endpoint->addr);
					if (written == (int)sizeof(ctx->serverinfo_packet))
					{
						endpoint->serverinfo_sent = true;
						endpoint->detect_serverinfo_sent = now;
					}
					else if (written == 0)
					{
						endpoint->detect_local_retries++;
						endpoint->detect_next_retry = now + 0.010;
						if (endpoint->detect_local_retries > PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES)
						{
							if (!endpoint->getinfo_sent)
							{
								NET_PortPingProbeFinishEndpoint(endpoint, progress);
								continue;
							}
							endpoint->serverinfo_sent = true;
						}
					}
					else
					{
						NET_PortPingProbeFinishEndpoint(endpoint, progress);
						continue;
					}
				}

				if (elapsed >= PORTPINGPROBE_TIMEOUT_MAX)
				{
					NET_PortPingProbeFinishEndpoint(endpoint, progress);
					continue;
				}

				if (!endpoint->serverinfo_sent)
				{
					double stagger_wait = q_max(0.0, PORTPINGPROBE_PROTOCOL_STAGGER - elapsed);
					if (endpoint->detect_next_retry > now)
						stagger_wait = q_max(stagger_wait, endpoint->detect_next_retry - now);
					wait_time = q_min(wait_time, stagger_wait);
				}
				wait_time = q_min(wait_time, q_max(0.0, PORTPINGPROBE_TIMEOUT_MAX - elapsed));
			}
			else if (endpoint->state == PORTPINGPROBE_EP_SAMPLING)
			{
				if (endpoint->sample_inflight && now >= endpoint->sample_deadline)
				{
					double cooldown_end = endpoint->supports_challenge
						? now
						: endpoint->sample_sent + PORTPINGPROBE_TIMEOUT_MAX;

					endpoint->sample_inflight = false;
					endpoint->sample_started = 0.0;
					endpoint->sample_local_retries = 0;
					endpoint->sample_index++;
					SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
					if (endpoint->sample_index >= PORTPINGPROBE_ENDPOINT_PROBES)
					{
						NET_PortPingProbeFinishEndpoint(endpoint, progress);
						continue;
					}
					endpoint->next_send_time = q_max(now + delay_sec, cooldown_end);
				}

				if (!endpoint->sample_inflight)
				{
					if (now >= endpoint->next_send_time)
					{
						byte packet[64];
						int packet_size;
						int written;
						double sample_timeout;

						if (endpoint->sample_started <= 0.0)
							endpoint->sample_started = now;

						NET_PortPingProbeDrainSocket(endpoint->landriver, endpoint->socket);
						if (endpoint->query == PORTPINGPROBE_QUERY_GETINFO)
						{
							if (endpoint->supports_challenge)
								q_snprintf(endpoint->sample_challenge, sizeof(endpoint->sample_challenge),
									"p%u", ++ctx->probe_token);
							else
								q_strlcpy(endpoint->sample_challenge, "p1", sizeof(endpoint->sample_challenge));
						}
						else
						{
							endpoint->sample_challenge[0] = '\0';
						}

						packet_size = NET_PortPingProbeBuildPacket(ctx, endpoint->query,
							endpoint->sample_challenge, packet, sizeof(packet));
						sample_timeout = NET_PortPingProbeAdaptiveTimeout(endpoint->detect_rtt, 0.0);
						endpoint->sample_sent = NET_PortPingProbeTime();
						written = (packet_size > 0)
							? ldrv->Write(endpoint->socket, packet, packet_size, &endpoint->addr)
							: -1;
						if (written == 0 &&
							endpoint->sample_local_retries < PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES &&
							(endpoint->sample_sent - endpoint->sample_started) < PORTPINGPROBE_TIMEOUT_MAX)
						{
							/* Bounded retry under transient local send buffer pressure. */
							endpoint->sample_local_retries++;
							endpoint->next_send_time = endpoint->sample_sent + 0.010;
						}
						else if (written != packet_size)
						{
							endpoint->sample_started = 0.0;
							endpoint->sample_local_retries = 0;
							endpoint->sample_index++;
							SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
							if (endpoint->sample_index >= PORTPINGPROBE_ENDPOINT_PROBES)
							{
								NET_PortPingProbeFinishEndpoint(endpoint, progress);
								continue;
							}
							endpoint->next_send_time = endpoint->sample_sent + delay_sec;
						}
						else
						{
							endpoint->sample_inflight = true;
							endpoint->sample_started = 0.0;
							endpoint->sample_local_retries = 0;
							endpoint->sample_deadline = endpoint->sample_sent + sample_timeout;
						}
					}

					if (!endpoint->sample_inflight)
						wait_time = q_min(wait_time, q_max(0.0, endpoint->next_send_time - now));
				}

				if (endpoint->sample_inflight)
					wait_time = q_min(wait_time, q_max(0.0, endpoint->sample_deadline - now));
			}

			active_endpoints++;
			if (endpoint->socket != INVALID_SOCKET &&
				((endpoint->state == PORTPINGPROBE_EP_DETECTING &&
				  (endpoint->getinfo_sent || endpoint->serverinfo_sent)) ||
				 endpoint->sample_inflight))
			{
#ifndef _WIN32
				if (endpoint->socket >= FD_SETSIZE)
				{
					NET_PortPingProbeFinishEndpoint(endpoint, progress);
					active_endpoints--;
					continue;
				}
				if (endpoint->socket > maxfd)
					maxfd = endpoint->socket;
#endif
				FD_SET(endpoint->socket, &readfds);
				waiting_sockets++;
			}
		}

		if (active_endpoints == 0)
			break;

		if (waiting_sockets == 0)
		{
			unsigned long sleep_ms = (unsigned long)(wait_time * 1000.0);
			Sys_Sleep(CLAMP(1UL, sleep_ms, 50UL));
			continue;
		}

		{
			struct timeval timeout;
			int selected;

			timeout.tv_sec = (long)wait_time;
			timeout.tv_usec = (long)((wait_time - timeout.tv_sec) * 1000000.0);
			if (timeout.tv_sec == 0 && timeout.tv_usec <= 0)
				timeout.tv_usec = 1;

#ifdef _WIN32
			selected = selectsocket(0, &readfds, NULL, NULL, &timeout);
#else
			selected = selectsocket((int)(maxfd + 1), &readfds, NULL, NULL, &timeout);
#endif
			if (selected == SOCKET_ERROR)
			{
				int err = SOCKETERRNO;
#ifdef _WIN32
				if (err == WSAEINTR)
#else
				if (err == EINTR)
#endif
					continue;
				Con_DPrintf("Port ping probe endpoint select failed: %s\n", socketerror(err));
				return -1;
			}
			if (selected == 0)
				continue;
		}

		for (i = 0; i < ctx->endpoint_count; i++)
		{
			portpingprobe_endpoint_t *endpoint = &ctx->endpoints[i];
			net_landriver_t *ldrv;
			struct qsockaddr recvaddr;
			byte recvbuf[2048];
			int ret;

			if (endpoint->state == PORTPINGPROBE_EP_DONE ||
				endpoint->socket == INVALID_SOCKET ||
				!FD_ISSET(endpoint->socket, &readfds))
				continue;

			ldrv = &net_landrivers[endpoint->landriver];
			while ((ret = ldrv->Read(endpoint->socket, recvbuf, sizeof(recvbuf), &recvaddr)) > 0)
			{
				double reply_time = NET_PortPingProbeTime();

				if (endpoint->state == PORTPINGPROBE_EP_DETECTING)
				{
					if (NET_PortPingProbeReplyValid(endpoint->landriver, &endpoint->addr,
						&recvaddr, recvbuf, ret, PORTPINGPROBE_QUERY_GETINFO, NULL))
					{
						endpoint->query = PORTPINGPROBE_QUERY_GETINFO;
						endpoint->supports_challenge = NET_PortPingProbeResponseHasChallenge(
							recvbuf, ret, "p1");
						endpoint->detect_rtt = reply_time - endpoint->detect_getinfo_sent;
					}
					else if (endpoint->serverinfo_sent &&
						NET_PortPingProbeReplyValid(endpoint->landriver, &endpoint->addr,
							&recvaddr, recvbuf, ret, PORTPINGPROBE_QUERY_SERVER_INFO, NULL))
					{
						endpoint->query = PORTPINGPROBE_QUERY_SERVER_INFO;
						endpoint->supports_challenge = false;
						endpoint->detect_rtt = reply_time - endpoint->detect_serverinfo_sent;
					}
					else
					{
						continue;
					}

					endpoint->state = PORTPINGPROBE_EP_SAMPLING;
					endpoint->sample_index = 0;
					endpoint->sample_inflight = false;
					endpoint->next_send_time = reply_time + delay_sec;
					break;
				}

				if (endpoint->state == PORTPINGPROBE_EP_SAMPLING && endpoint->sample_inflight &&
					NET_PortPingProbeReplyValid(endpoint->landriver, &endpoint->addr,
						&recvaddr, recvbuf, ret, endpoint->query,
						endpoint->supports_challenge ? endpoint->sample_challenge : NULL))
				{
					endpoint->samples[endpoint->replies++] = reply_time - endpoint->sample_sent;
					endpoint->sample_inflight = false;
					endpoint->sample_index++;
					SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
					if (endpoint->sample_index >= PORTPINGPROBE_ENDPOINT_PROBES)
					{
						NET_PortPingProbeFinishEndpoint(endpoint, progress);
					}
					else
					{
						endpoint->next_send_time = reply_time + delay_sec;
					}
					break;
				}
			}

			if (ret < 0 && endpoint->state != PORTPINGPROBE_EP_DONE)
				NET_PortPingProbeFinishEndpoint(endpoint, progress);
		}
	}

	for (i = 0; i < ctx->endpoint_count; i++)
	{
		portpingprobe_endpoint_t *endpoint = &ctx->endpoints[i];
		if (endpoint->replies >= 2)
		{
			double score;

			NET_PortPingProbeCalculateSampleStats(endpoint->samples, endpoint->replies,
				&endpoint->median_rtt, &endpoint->jitter);
			score = endpoint->median_rtt + endpoint->jitter;
			Con_DPrintf("Port probe endpoint %s via %s: median %.2f ms, jitter %.2f ms (%d/%d replies)\n",
				net_landrivers[endpoint->landriver].AddrToString(&endpoint->addr, false),
				net_landrivers[endpoint->landriver].name,
				endpoint->median_rtt * 1000.0, endpoint->jitter * 1000.0,
				endpoint->replies, PORTPINGPROBE_ENDPOINT_PROBES);
			if (best_endpoint < 0 ||
				endpoint->replies > ctx->endpoints[best_endpoint].replies ||
				(endpoint->replies == ctx->endpoints[best_endpoint].replies && score < best_score))
			{
				best_endpoint = i;
				best_score = score;
			}
		}
		else
		{
			Con_DPrintf("Port probe endpoint %s via %s rejected: %d/%d replies\n",
				net_landrivers[endpoint->landriver].AddrToString(&endpoint->addr, false),
				net_landrivers[endpoint->landriver].name,
				endpoint->replies, PORTPINGPROBE_ENDPOINT_PROBES);
		}
	}

	return best_endpoint;
}

static void NET_PortPingProbeConsiderFinalist(portpingprobe_ctx_t *ctx, int finalists[PORTPINGPROBE_FINALISTS],
	int candidate_index)
{
	portpingprobe_candidate_t *candidate = &ctx->candidates[candidate_index];
	int position;
	int move;

	for (position = 0; position < ctx->finalist_count; position++)
	{
		if (candidate->discovery_rtt < ctx->candidates[finalists[position]].discovery_rtt)
			break;
	}

	if (position < PORTPINGPROBE_FINALISTS)
	{
		if (ctx->finalist_count == PORTPINGPROBE_FINALISTS)
		{
			portpingprobe_candidate_t *evicted = &ctx->candidates[finalists[PORTPINGPROBE_FINALISTS - 1]];
			if (evicted->socket != INVALID_SOCKET)
			{
				net_landrivers[ctx->landriver].Close_Socket(evicted->socket);
				evicted->socket = INVALID_SOCKET;
			}
		}
		else
		{
			ctx->finalist_count++;
		}

		for (move = ctx->finalist_count - 1; move > position; move--)
			finalists[move] = finalists[move - 1];
		finalists[position] = candidate_index;
		/* Keep finalist socket open across discovery into confirmation. */
	}
	else if (candidate->socket != INVALID_SOCKET)
	{
		net_landrivers[ctx->landriver].Close_Socket(candidate->socket);
		candidate->socket = INVALID_SOCKET;
	}
}

static qboolean NET_PortPingProbeRunDiscovery(portpingprobe_ctx_t *ctx,
	int finalists[PORTPINGPROBE_FINALISTS], double discovery_timeout, int *progress)
{
	net_landriver_t *ldrv = &net_landrivers[ctx->landriver];
	portpingprobe_inflight_t inflight[PORTPINGPROBE_MAX_CONCURRENT];
	int inflight_count = 0;
	int next_candidate = 0;
	const double base_interval = q_max(PORTPINGPROBE_MIN_SEND_INTERVAL, ctx->delay_ms / 1000.0);
	const double max_backoff_interval = q_max(PORTPINGPROBE_MAX_BACKOFF_INTERVAL, base_interval * 4.0);
	double send_interval = base_interval;
	int active_concurrent = PORTPINGPROBE_MAX_CONCURRENT;
	double next_send_time = 0.0;
	int consecutive_timeouts = 0;
	int consecutive_replies = 0;
	int candidate_local_retries = 0;
	int consecutive_local_send_fails = 0;
	qboolean stop_launching = false;

	if (ctx->query == PORTPINGPROBE_QUERY_NONE)
		return false;

	while ((!stop_launching && next_candidate < ctx->num_probes) || inflight_count > 0)
	{
		double now;
		double wait_time = PORTPINGPROBE_SELECT_SLICE;
		fd_set readfds;
		int k;
#ifndef _WIN32
		sys_socket_t maxfd = 0;
#endif

		if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
			return false;

		now = NET_PortPingProbeTime();
		while (!stop_launching && next_candidate < ctx->num_probes &&
			inflight_count < active_concurrent && now >= next_send_time)
		{
			int idx = next_candidate;
			portpingprobe_candidate_t *candidate = &ctx->candidates[idx];
			sys_socket_t sock = candidate->socket;
			byte packet[64];
			char challenge[24];
			int packet_size;
			int bind_attempt;
			int written;
			double sent_time;

			if (sock == INVALID_SOCKET)
			{
				for (bind_attempt = 0; bind_attempt <= PORTPINGPROBE_BIND_RETRIES; bind_attempt++)
				{
					if (candidate->port <= 0)
						break;
					sock = NET_PortPingProbeOpenSocket(ctx->landriver, candidate->port);
					if (sock != INVALID_SOCKET)
					{
#ifndef _WIN32
						if (sock >= FD_SETSIZE)
						{
							ldrv->Close_Socket(sock);
							sock = INVALID_SOCKET;
							break;
						}
#endif
						break;
					}

					if (bind_attempt < PORTPINGPROBE_BIND_RETRIES)
					{
						int replacement = NET_PortPingProbePickPort(ctx);
						if (replacement <= 0)
							break;
						candidate->port = replacement;
						ctx->bind_replacements++;
					}
				}

				if (sock == INVALID_SOCKET)
				{
					next_candidate++;
					candidate_local_retries = 0;
					SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
					continue;
				}
				candidate->socket = sock;
			}

			/* Match the exact getinfo format confirmed during endpoint detection. */
			if (ctx->query == PORTPINGPROBE_QUERY_GETINFO)
			{
				if (ctx->supports_challenge)
					q_snprintf(challenge, sizeof(challenge), "p%u", ++ctx->probe_token);
				else
					q_strlcpy(challenge, "p1", sizeof(challenge));
			}
			else
			{
				challenge[0] = '\0';
			}

			packet_size = NET_PortPingProbeBuildPacket(ctx, ctx->query,
				challenge[0] ? challenge : NULL, packet, sizeof(packet));
			sent_time = NET_PortPingProbeTime();
			written = (packet_size > 0)
				? ldrv->Write(sock, packet, packet_size, &ctx->target_addr)
				: -1;
			if (written == 0)
			{
				/* Transient local send buffer pressure: retry the same port up to a
				 * bounded limit without classifying it as a network timeout. */
				candidate_local_retries++;
				consecutive_local_send_fails++;
				next_send_time = sent_time + send_interval;
				now = sent_time;
				if (consecutive_local_send_fails >= PORTPINGPROBE_DISCOVERY_MAX_CONSECUTIVE_SEND_FAILS)
				{
					int skipped;
					ldrv->Close_Socket(sock);
					candidate->socket = INVALID_SOCKET;
					stop_launching = true;
					ctx->discovery_stopped_early = true;
					skipped = ctx->num_probes - next_candidate;
					if (skipped > 0)
					{
						*progress += skipped;
						SDL_SetAtomicInt(&portpingprobe_progress, *progress);
					}
					Con_DPrintf("Port probe discovery stopped early after %d consecutive local send failures\n",
						consecutive_local_send_fails);
					break;
				}
				if (candidate_local_retries > PORTPINGPROBE_DISCOVERY_LOCAL_SEND_RETRIES)
				{
					ldrv->Close_Socket(sock);
					candidate->socket = INVALID_SOCKET;
					next_candidate++;
					candidate_local_retries = 0;
					SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
				}
				break;
			}
			if (written != packet_size)
			{
				ldrv->Close_Socket(sock);
				candidate->socket = INVALID_SOCKET;
				next_candidate++;
				candidate_local_retries = 0;
				SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
				continue;
			}

			next_candidate++;
			candidate_local_retries = 0;
			consecutive_local_send_fails = 0;
			ctx->probed_ports++;
			inflight[inflight_count].candidate_index = idx;
			q_strlcpy(inflight[inflight_count].challenge,
				ctx->supports_challenge ? challenge : "",
				sizeof(inflight[inflight_count].challenge));
			inflight[inflight_count].sent_time = sent_time;
			inflight[inflight_count].deadline = sent_time + discovery_timeout;
			inflight_count++;
			next_send_time = sent_time + send_interval;
			now = sent_time;
		}

		if (inflight_count == 0)
		{
			if (stop_launching || next_candidate >= ctx->num_probes)
				break;
			now = NET_PortPingProbeTime();
			if (next_send_time > now)
			{
				unsigned long sleep_ms = (unsigned long)((next_send_time - now) * 1000.0);
				Sys_Sleep(CLAMP(1UL, sleep_ms, 50UL));
			}
			continue;
		}

		now = NET_PortPingProbeTime();
		FD_ZERO(&readfds);
		for (k = 0; k < inflight_count; k++)
		{
			sys_socket_t sock = ctx->candidates[inflight[k].candidate_index].socket;
			double remaining = inflight[k].deadline - now;
			if (remaining < wait_time)
				wait_time = q_max(0.0, remaining);
#ifndef _WIN32
			if (sock > maxfd)
				maxfd = sock;
#endif
			FD_SET(sock, &readfds);
		}
		if (!stop_launching && next_candidate < ctx->num_probes &&
			inflight_count < active_concurrent)
		{
			double until_send = next_send_time - now;
			if (until_send < wait_time)
				wait_time = q_max(0.0, until_send);
		}

		{
			struct timeval timeout;
			int selected;

			timeout.tv_sec = (long)wait_time;
			timeout.tv_usec = (long)((wait_time - timeout.tv_sec) * 1000000.0);
			if (timeout.tv_sec == 0 && timeout.tv_usec <= 0)
				timeout.tv_usec = 1;

#ifdef _WIN32
			selected = selectsocket(0, &readfds, NULL, NULL, &timeout);
#else
			selected = selectsocket((int)(maxfd + 1), &readfds, NULL, NULL, &timeout);
#endif
			if (selected == SOCKET_ERROR)
			{
				int err = SOCKETERRNO;
#ifdef _WIN32
				if (err == WSAEINTR)
#else
				if (err == EINTR)
#endif
					continue;
				Con_DPrintf("Port ping probe discovery select failed: %s\n", socketerror(err));
				return false;
			}

			if (selected > 0)
			{
				for (k = 0; k < inflight_count; )
				{
					int idx = inflight[k].candidate_index;
					portpingprobe_candidate_t *candidate = &ctx->candidates[idx];
					struct qsockaddr recvaddr;
					byte recvbuf[2048];
					qboolean got_reply = false;
					double rtt = -1.0;
					int ret = 0;

					if (!FD_ISSET(candidate->socket, &readfds))
					{
						k++;
						continue;
					}

					while ((ret = ldrv->Read(candidate->socket, recvbuf, sizeof(recvbuf), &recvaddr)) > 0)
					{
						double reply_time = NET_PortPingProbeTime();
						if (NET_PortPingProbeReplyValid(ctx->landriver, &ctx->target_addr,
							&recvaddr, recvbuf, ret, ctx->query,
							inflight[k].challenge[0] ? inflight[k].challenge : NULL))
						{
							got_reply = true;
							rtt = reply_time - inflight[k].sent_time;
							break;
						}
					}

					if (got_reply)
					{
						candidate->discovery_rtt = rtt;
						ctx->responsive_ports++;
						NET_PortPingProbeConsiderFinalist(ctx, finalists, idx);
						inflight[k] = inflight[--inflight_count];
						SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
						consecutive_timeouts = 0;
						consecutive_replies++;
						if (consecutive_replies >= 8)
						{
							if (send_interval > base_interval)
								send_interval = q_max(base_interval, send_interval * 0.75);
							if (active_concurrent < PORTPINGPROBE_MAX_CONCURRENT)
								active_concurrent = q_min(PORTPINGPROBE_MAX_CONCURRENT, active_concurrent + 2);
							consecutive_replies = 0;
						}
						continue;
					}

					if (ret < 0)
					{
						ldrv->Close_Socket(candidate->socket);
						candidate->socket = INVALID_SOCKET;
						inflight[k] = inflight[--inflight_count];
						SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
						continue;
					}

					k++;
				}
			}
		}

		now = NET_PortPingProbeTime();
		for (k = 0; k < inflight_count; )
		{
			if (now >= inflight[k].deadline)
			{
				int idx = inflight[k].candidate_index;
				portpingprobe_candidate_t *candidate = &ctx->candidates[idx];
				if (candidate->socket != INVALID_SOCKET)
				{
					ldrv->Close_Socket(candidate->socket);
					candidate->socket = INVALID_SOCKET;
				}
				inflight[k] = inflight[--inflight_count];
				SDL_SetAtomicInt(&portpingprobe_progress, ++(*progress));
				consecutive_replies = 0;
				consecutive_timeouts++;

				if (consecutive_timeouts >= 3 && (consecutive_timeouts % 3) == 0)
				{
					send_interval = q_max(base_interval,
						q_min(max_backoff_interval, send_interval * 1.5));
					active_concurrent = q_max(PORTPINGPROBE_MIN_CONCURRENT, active_concurrent - 2);
				}

				if (!stop_launching && consecutive_timeouts >= PORTPINGPROBE_CONSECUTIVE_TIMEOUT_CUTOFF)
				{
					int skipped = ctx->num_probes - next_candidate;
					stop_launching = true;
					ctx->discovery_stopped_early = true;
					if (skipped > 0)
					{
						*progress += skipped;
						SDL_SetAtomicInt(&portpingprobe_progress, *progress);
					}
					Con_DPrintf("Port probe discovery stopped early after %d consecutive timeouts (%d/%d probed, %d responsive)\n",
						consecutive_timeouts, ctx->probed_ports, ctx->num_probes, ctx->responsive_ports);
				}
				continue;
			}
			k++;
		}
	}

	if (ctx->bind_replacements > 0)
		Con_DPrintf("Port probe replaced %d unavailable source ports during discovery\n",
			ctx->bind_replacements);

	return true;
}

static int NET_PortPingProbeWorker(void *data)
{
	portpingprobe_ctx_t *ctx = data;
	int finalists[PORTPINGPROBE_FINALISTS];
	int progress = 0;
	int best_endpoint = -1;
	double adaptive_timeout = PORTPINGPROBE_TIMEOUT_MAX;
	int required_replies;
	int max_misses;
	int unused_finalist_slots;
	int round;
	int i;

	if (!ctx)
		return 0;

	/* The socket drivers can also print on errors. Hand all messages back with the result. */
	Con_SetThreadPrintCapture(NET_PortPingProbe_CapturePrint, ctx);

	/* DNS may block for seconds on a broken resolver, so endpoint discovery is
	 * part of the worker too. The landriver table stays alive until this thread
	 * is joined by NET_PortPingProbe_Shutdown. */
	for (i = 0; i < net_numlandrivers; i++)
	{
		portpingprobe_endpoint_t *endpoint;

		if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
			goto finished;
		if (!net_landrivers[i].initialized ||
			!net_landrivers[i].GetAddrFromName ||
			!NET_PortPingProbeLandriverMatchesHostKind(&net_landrivers[i], ctx->address_kind) ||
			ctx->endpoint_count >= MAX_NET_DRIVERS)
			continue;
		endpoint = &ctx->endpoints[ctx->endpoint_count];
		if (net_landrivers[i].GetAddrFromName(ctx->resolve_address,
			&endpoint->addr) == -1)
			continue;
		endpoint->landriver = i;
		endpoint->socket = INVALID_SOCKET;
		ctx->endpoint_count++;
	}

	/* Keep the published work total stable while accounting for enabled
	 * address families that did not resolve to a usable endpoint. */
	progress += (ctx->enabled_endpoint_count - ctx->endpoint_count) *
		PORTPINGPROBE_ENDPOINT_PROBES;
	SDL_SetAtomicInt(&portpingprobe_progress, progress);

	/* Select the destination first (probing resolved families in parallel).
	 * Source-port results are meaningful only for the exact address family and
	 * route that will be used by the connection. */
	best_endpoint = NET_PortPingProbeSelectEndpoint(ctx, &progress);
	if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
		goto finished;

	if (best_endpoint < 0)
	{
		ctx->landriver = -1;
		memset(&ctx->target_addr, 0, sizeof(ctx->target_addr));
		ctx->query = PORTPINGPROBE_QUERY_NONE;
		goto finished;
	}

	ctx->landriver = ctx->endpoints[best_endpoint].landriver;
	ctx->target_addr = ctx->endpoints[best_endpoint].addr;
	ctx->query = ctx->endpoints[best_endpoint].query;
	ctx->supports_challenge = ctx->endpoints[best_endpoint].supports_challenge;
	adaptive_timeout = NET_PortPingProbeAdaptiveTimeout(
		ctx->endpoints[best_endpoint].median_rtt,
		ctx->endpoints[best_endpoint].jitter);
	ctx->adaptive_timeout = adaptive_timeout;
	Con_DPrintf("Port ping probe selected %s via %s using %s replies%s (adaptive timeout %.0f ms)\n",
		net_landrivers[ctx->landriver].AddrToString(&ctx->target_addr, false),
		net_landrivers[ctx->landriver].name,
		ctx->query == PORTPINGPROBE_QUERY_GETINFO ? "getinfo" : "NetQuake server-info",
		ctx->supports_challenge ? " with challenge" : "",
		adaptive_timeout * 1000.0);

	if (ctx->background && ctx->origin_landriver >= 0)
	{
		int baseline_ep = -1;
		for (i = 0; i < ctx->endpoint_count; i++)
		{
			if (ctx->endpoints[i].landriver == ctx->origin_landriver &&
				ctx->endpoints[i].query != PORTPINGPROBE_QUERY_NONE)
			{
				baseline_ep = i;
				break;
			}
		}
		if (baseline_ep >= 0)
		{
			double ep_timeout = NET_PortPingProbeAdaptiveTimeout(
				ctx->endpoints[baseline_ep].median_rtt,
				ctx->endpoints[baseline_ep].jitter);
			ctx->baseline_landriver = ctx->endpoints[baseline_ep].landriver;
			ctx->baseline_target_addr = ctx->endpoints[baseline_ep].addr;
			ctx->baseline_query = ctx->endpoints[baseline_ep].query;
			ctx->baseline_supports_challenge = ctx->endpoints[baseline_ep].supports_challenge;
			if (ep_timeout > ctx->adaptive_timeout)
				ctx->adaptive_timeout = ep_timeout;
		}
	}

	if (!NET_PortPingProbeRunDiscovery(ctx, finalists, adaptive_timeout, &progress))
		goto finished;

	NET_PortPingProbeComputeDiscoverySpread(ctx);

	unused_finalist_slots = q_min(ctx->num_probes, PORTPINGPROBE_FINALISTS) - ctx->finalist_count;
	if (unused_finalist_slots > 0)
	{
		progress += unused_finalist_slots * ctx->port_probes;
		SDL_SetAtomicInt(&portpingprobe_progress, progress);
	}

	/* Mode 1 requires 100% confirmation replies before interrupting an active
	 * connection so a 4/5 finalist never crowds out a reliable 5/5 finalist.
	 * Mode 2 retains the 80% threshold. */
	required_replies = ctx->background
		? ctx->port_probes
		: (ctx->port_probes * 4 + 4) / 5;
	max_misses = ctx->port_probes - required_replies;

	/* Serial, rotating confirmation rounds preserve clean median/jitter scoring. */
	for (round = 0; round < ctx->port_probes; round++)
	{
		int offset;
		for (offset = 0; offset < ctx->finalist_count; offset++)
		{
			int slot = (offset + round) % ctx->finalist_count;
			portpingprobe_candidate_t *candidate = &ctx->candidates[finalists[slot]];
			char challenge[24];
			double sent_time = 0.0;
			qboolean send_failed = false;
			double rtt = -1;

			if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
				goto finished;
			if (candidate->eliminated || candidate->socket == INVALID_SOCKET)
			{
				SDL_SetAtomicInt(&portpingprobe_progress, ++progress);
				continue;
			}

			if (!ctx->supports_challenge && candidate->cooldown_until > 0.0)
			{
				NET_PortPingProbeWaitUntilInterruptible(candidate->cooldown_until);
				candidate->cooldown_until = 0.0;
				if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
					goto finished;
			}

			if (ctx->query == PORTPINGPROBE_QUERY_GETINFO)
			{
				if (ctx->supports_challenge)
					q_snprintf(challenge, sizeof(challenge), "p%u", ++ctx->probe_token);
				else
					q_strlcpy(challenge, "p1", sizeof(challenge));
			}
			else
				challenge[0] = '\0';

			rtt = NET_PortPingProbeSocket(ctx, candidate->socket, ctx->query,
				challenge[0] ? challenge : NULL, ctx->supports_challenge,
				adaptive_timeout, true, &sent_time, &send_failed);
			if (rtt >= 0 && candidate->replies < PORTPINGPROBE_MAX_PORT_PROBES)
			{
				candidate->samples[candidate->replies++] = rtt;
			}
			else
			{
				candidate->misses++;
				if (candidate->misses > max_misses)
				{
					candidate->eliminated = true;
					net_landrivers[ctx->landriver].Close_Socket(candidate->socket);
					candidate->socket = INVALID_SOCKET;
				}
				else if (!send_failed && !ctx->supports_challenge && sent_time > 0.0)
				{
					/* Without a challenge ID, wait out any late reply from this
					 * timed-out probe before reusing this socket on the next round. */
					candidate->cooldown_until = sent_time + PORTPINGPROBE_TIMEOUT_MAX;
				}
			}
			SDL_SetAtomicInt(&portpingprobe_progress, ++progress);

			if (ctx->delay_ms > 0)
				NET_PortPingProbeSleepInterruptible(ctx->delay_ms);
		}
	}

	ctx->confirmed_count = 0;
	for (i = 0; i < ctx->finalist_count; i++)
	{
		int index = finalists[i];
		portpingprobe_candidate_t *candidate = &ctx->candidates[index];
		portpingprobe_confirmed_t entry;
		int pos;
		int move;

		if (candidate->replies < required_replies)
		{
			Con_DPrintf("Port probe finalist %d rejected: %d/%d replies\n",
				candidate->port, candidate->replies, ctx->port_probes);
			continue;
		}
		NET_PortPingProbeCalculateStats(candidate);
		entry.port = candidate->port;
		entry.discovery_rtt = candidate->discovery_rtt;
		entry.median_rtt = candidate->median_rtt;
		entry.min_rtt = candidate->min_rtt;
		entry.jitter = candidate->jitter;
		entry.replies = candidate->replies;
		entry.score = candidate->median_rtt + candidate->jitter;
		entry.socket = candidate->socket;
		candidate->socket = INVALID_SOCKET;

		Con_DPrintf("Port probe finalist %d: discovery %.2f ms, median %.2f ms, min %.2f ms, jitter %.2f ms (%d/%d replies)\n",
			entry.port, entry.discovery_rtt * 1000.0,
			entry.median_rtt * 1000.0, entry.min_rtt * 1000.0,
			entry.jitter * 1000.0,
			entry.replies, ctx->port_probes);

		for (pos = 0; pos < ctx->confirmed_count; pos++)
		{
			if (entry.score < ctx->confirmed[pos].score ||
				(entry.score == ctx->confirmed[pos].score &&
				 entry.replies > ctx->confirmed[pos].replies))
				break;
		}
		for (move = ctx->confirmed_count; move > pos; move--)
			ctx->confirmed[move] = ctx->confirmed[move - 1];
		ctx->confirmed[pos] = entry;
		ctx->confirmed_count++;
	}

	if (ctx->confirmed_count > 0 && !ctx->background)
	{
		ctx->best_port = ctx->confirmed[0].port;
		ctx->best_rtt = ctx->confirmed[0].median_rtt;
		ctx->best_min_rtt = ctx->confirmed[0].min_rtt;
		ctx->best_jitter = ctx->confirmed[0].jitter;
		ctx->best_replies = ctx->confirmed[0].replies;
		ctx->best_socket = ctx->confirmed[0].socket;
		ctx->confirmed[0].socket = INVALID_SOCKET;
		for (i = 1; i < ctx->confirmed_count; i++)
		{
			if (ctx->confirmed[i].socket != INVALID_SOCKET)
			{
				net_landrivers[ctx->landriver].Close_Socket(ctx->confirmed[i].socket);
				ctx->confirmed[i].socket = INVALID_SOCKET;
			}
		}
	}

finished:
	for (i = 0; i < ctx->endpoint_count; i++)
		NET_PortPingProbeCloseEndpointSocket(&ctx->endpoints[i]);
	if (ctx->candidates && ctx->landriver >= 0 && ctx->landriver < net_numlandrivers)
	{
		for (i = 0; i < ctx->num_probes; i++)
		{
			if (ctx->candidates[i].socket != INVALID_SOCKET)
			{
				net_landrivers[ctx->landriver].Close_Socket(ctx->candidates[i].socket);
				ctx->candidates[i].socket = INVALID_SOCKET;
			}
		}
	}

	if (SDL_GetAtomicInt(&portpingprobe_abort_requested))
	{
		if (ctx->landriver >= 0 && ctx->landriver < net_numlandrivers)
		{
			if (ctx->best_socket != INVALID_SOCKET)
			{
				net_landrivers[ctx->landriver].Close_Socket(ctx->best_socket);
				ctx->best_socket = INVALID_SOCKET;
			}
			for (i = 0; i < ctx->confirmed_count; i++)
			{
				if (ctx->confirmed[i].socket != INVALID_SOCKET)
				{
					net_landrivers[ctx->landriver].Close_Socket(ctx->confirmed[i].socket);
					ctx->confirmed[i].socket = INVALID_SOCKET;
				}
			}
		}
		ctx->worker_aborted = true;
	}

	/* Keep portpingprobe_status at PROBING/ABORT until the main thread joins this
	 * worker and publishes portpingprobe_result, so COMPLETED always implies a
	 * joined context and a valid result. */
	Con_SetThreadPrintCapture(NULL, NULL);
	SDL_SetAtomicInt(&portpingprobe_worker_running, 0);
	return 0;
}

static void NET_PortPingProbe_ReapFinishedContext(void)
{
	portpingprobe_ctx_t *ctx = portpingprobe_ctx;

	if (!ctx || SDL_GetAtomicInt(&portpingprobe_worker_running))
		return;

	portpingprobe_ctx = NULL;
	if (ctx->thread)
	{
		SDL_WaitThread(ctx->thread, NULL);
		ctx->thread = NULL;
	}
	if (portpingprobe_console_inline)
	{
		Con_SafePrintf("\n");
		portpingprobe_console_inline = false;
	}
	NET_PortPingProbe_FreeContext(ctx);
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	portpingprobe_last_percent = -1;
	portpingprobe_abort_quiet = false;
}

typedef struct portpingprobe_rank_item_s
{
	double abs_diff;
	int sign;
} portpingprobe_rank_item_t;

static int NET_PortPingProbeCompareRankItem(const void *a, const void *b)
{
	double da = ((const portpingprobe_rank_item_t *)a)->abs_diff;
	double db = ((const portpingprobe_rank_item_t *)b)->abs_diff;
	if (da < db)
		return -1;
	if (da > db)
		return 1;
	return 0;
}

qboolean NET_PortPingProbe_IsPairing(void)
{
	return portpingprobe_ctx != NULL && portpingprobe_ctx->pairing.active;
}

static qboolean NET_PortPingProbe_TryConsumePairedLiveReply(const qsocket_t *sock,
	const struct qsockaddr *recvaddr, const byte *data, int length)
{
	portpingprobe_ctx_t *ctx = portpingprobe_ctx;
	portpingprobe_paired_t *p;
	double rtt;

	if (!ctx || !ctx->pairing.active || !ctx->pairing.inflight ||
		ctx->pairing.live_replied || !sock || sock != ctx->origin_netcon)
		return false;

	p = &ctx->pairing;
	if (!NET_PortPingProbeReplyValid(ctx->baseline_landriver, &ctx->baseline_target_addr,
		recvaddr, data, length, ctx->baseline_query,
		ctx->baseline_supports_challenge ? p->live_challenge : NULL))
		return false;

	rtt = NET_PortPingProbeTime() - p->sent_time;
	if (rtt < 0.0)
		rtt = 0.0;
	p->live_rtt = rtt;
	p->live_replied = true;
	return true;
}

static qboolean NET_PortPingProbeEvaluatePaired(const portpingprobe_paired_t *p,
	qboolean sustained_loss, int cur_loss,
	double *out_live_min, double *out_cand_min, double *out_mean_diff,
	qboolean *out_loss_recovery, qboolean *out_try_next,
	char *reason, size_t reason_size)
{
	double sorted_diff[PORTPINGPROBE_PAIRED_PROBES];
	double sorted_live[PORTPINGPROBE_PAIRED_PROBES];
	double sorted_cand[PORTPINGPROBE_PAIRED_PROBES];
	portpingprobe_rank_item_t ranked[PORTPINGPROBE_PAIRED_PROBES];
	double live_median = 0.0;
	double live_mad = 0.0;
	double cand_median = 0.0;
	double cand_mad = 0.0;
	double live_min = 0.0;
	double cand_min = 0.0;
	double mean_diff = 0.0;
	double median_diff = 0.0;
	double trimmed_diff = 0.0;
	double wilcoxon_z = 0.0;
	int wins = 0;
	int losses = 0;
	int nz_count = 0;
	int n;
	int i;

	if (out_live_min)
		*out_live_min = 0.0;
	if (out_cand_min)
		*out_cand_min = 0.0;
	if (out_mean_diff)
		*out_mean_diff = 0.0;
	if (out_loss_recovery)
		*out_loss_recovery = false;
	if (out_try_next)
		*out_try_next = false;

	if (!p)
		return false;

	if (p->live_replies > 0)
	{
		memcpy(sorted_live, p->live_samples, (size_t)p->live_replies * sizeof(sorted_live[0]));
		qsort(sorted_live, (size_t)p->live_replies, sizeof(sorted_live[0]), NET_PortPingProbeCompareDouble);
		live_min = sorted_live[0];
		NET_PortPingProbeCalculateSampleStats(p->live_samples, p->live_replies, &live_median, &live_mad);
		if (out_live_min)
			*out_live_min = live_min;
	}

	if (p->cand_replies > 0)
	{
		memcpy(sorted_cand, p->cand_samples, (size_t)p->cand_replies * sizeof(sorted_cand[0]));
		qsort(sorted_cand, (size_t)p->cand_replies, sizeof(sorted_cand[0]), NET_PortPingProbeCompareDouble);
		cand_min = sorted_cand[0];
		NET_PortPingProbeCalculateSampleStats(p->cand_samples, p->cand_replies, &cand_median, &cand_mad);
		if (out_cand_min)
			*out_cand_min = cand_min;
	}

	n = p->both_count;
	if (n < PORTPINGPROBE_PAIRED_MIN_BOTH ||
		p->cand_replies < PORTPINGPROBE_PAIRED_MIN_CAND_REPLIES ||
		p->cand_replies < q_min(PORTPINGPROBE_PAIRED_PROBES - 1, p->live_replies))
	{
		if (out_try_next && p->cand_replies < p->live_replies)
			*out_try_next = true;
		q_snprintf(reason, reason_size,
			"insufficient paired replies (live %d/%d, candidate %d/%d, paired %d/%d)",
			p->live_replies, PORTPINGPROBE_PAIRED_PROBES,
			p->cand_replies, PORTPINGPROBE_PAIRED_PROBES,
			n, PORTPINGPROBE_PAIRED_PROBES);
		return false;
	}

	memcpy(sorted_diff, p->diff_samples, (size_t)n * sizeof(sorted_diff[0]));
	qsort(sorted_diff, (size_t)n, sizeof(sorted_diff[0]), NET_PortPingProbeCompareDouble);
	for (i = 0; i < n; i++)
	{
		mean_diff += sorted_diff[i];
		if (sorted_diff[i] > 0.0005)
			wins++;
		else if (sorted_diff[i] < -0.0005)
			losses++;
		if (fabs(sorted_diff[i]) > 0.00025)
		{
			ranked[nz_count].abs_diff = fabs(sorted_diff[i]);
			ranked[nz_count].sign = sorted_diff[i] > 0.0 ? 1 : -1;
			nz_count++;
		}
	}
	mean_diff /= (double)n;
	median_diff = (n & 1) ? sorted_diff[n / 2] : (sorted_diff[n / 2 - 1] + sorted_diff[n / 2]) * 0.5;
	for (i = 1; i < n - 1; i++)
		trimmed_diff += sorted_diff[i];
	trimmed_diff /= (double)(n - 2);

	if (out_mean_diff)
		*out_mean_diff = mean_diff;

	if (nz_count > 0)
	{
		double w_plus = 0.0;
		double mu;
		double sd;

		qsort(ranked, (size_t)nz_count, sizeof(ranked[0]), NET_PortPingProbeCompareRankItem);
		i = 0;
		while (i < nz_count)
		{
			int j = i + 1;
			double avg_rank;
			int k;

			while (j < nz_count && fabs(ranked[j].abs_diff - ranked[i].abs_diff) <= 1e-6)
				j++;
			avg_rank = ((double)(i + 1) + (double)j) * 0.5;
			for (k = i; k < j; k++)
			{
				if (ranked[k].sign > 0)
					w_plus += avg_rank;
			}
			i = j;
		}
		mu = (double)nz_count * (double)(nz_count + 1) * 0.25;
		sd = sqrt((double)nz_count * (double)(nz_count + 1) * (double)(2 * nz_count + 1) / 24.0);
		if (sd > 0.0)
			wilcoxon_z = (w_plus - mu) / sd;
	}

	Con_DPrintf("Port probe paired result (%d/%d pairs, live %d/%d, cand %d/%d): mean %+.2f ms, trimmed %+.2f ms, median %+.2f ms, z=%.2f (wins %d, losses %d), min %.1f vs %.1f ms, jitter %.1f vs %.1f ms, loss %d%%%s\n",
		n, PORTPINGPROBE_PAIRED_PROBES,
		p->live_replies, PORTPINGPROBE_PAIRED_PROBES,
		p->cand_replies, PORTPINGPROBE_PAIRED_PROBES,
		mean_diff * 1000.0, trimmed_diff * 1000.0, median_diff * 1000.0,
		wilcoxon_z, wins, losses,
		live_min * 1000.0, cand_min * 1000.0,
		live_mad * 1000.0, cand_mad * 1000.0,
		cur_loss, sustained_loss ? " (sustained)" : "");

	if (cand_mad > live_mad + PORTPINGPROBE_MAX_JITTER_REGRESSION)
	{
		if (out_try_next)
			*out_try_next = true;
		q_snprintf(reason, reason_size,
			"candidate jitter regressed in paired test (cand %.2f ms vs live %.2f ms)",
			cand_mad * 1000.0, live_mad * 1000.0);
		return false;
	}

	if (mean_diff >= PORTPINGPROBE_MIN_RECONNECT_GAIN)
	{
		qboolean consistent = (nz_count >= 6 &&
			wilcoxon_z >= PORTPINGPROBE_PAIRED_WILCOXON_Z &&
			median_diff >= PORTPINGPROBE_PAIRED_MEDIAN_MIN &&
			trimmed_diff >= PORTPINGPROBE_PAIRED_MEDIAN_MIN);
		qboolean pure_uplink = (losses == 0 && wins >= 2 &&
			trimmed_diff >= PORTPINGPROBE_MIN_RECONNECT_GAIN);
		if (consistent || pure_uplink)
			return true;
	}

	if (sustained_loss &&
		p->cand_replies >= PORTPINGPROBE_PAIRED_PROBES - 1 &&
		p->cand_replies >= p->live_replies &&
		mean_diff >= -0.002 &&
		median_diff >= -0.005)
	{
		if (out_loss_recovery)
			*out_loss_recovery = true;
		return true;
	}

	q_snprintf(reason, reason_size,
		"paired test showed no consistent gain (mean %+.2f ms, trimmed %+.2f ms, median %+.2f ms, z=%.2f)",
		mean_diff * 1000.0, trimmed_diff * 1000.0, median_diff * 1000.0, wilcoxon_z);
	return false;
}

static void NET_PortPingProbe_FinishMode1(portpingprobe_ctx_t *ctx, int selected,
	double live_min, double cand_min, double mean_diff,
	qboolean loss_recovery, const char *keep_reason)
{
	char display_addr[MAX_SERVER_ADDRESS_LEN * 2];

	if (!ctx)
		return;

	portpingprobe_ctx = NULL;
	NET_HostnameCache_FormatDetailedDisplay(ctx->connect_addr, net_hostport,
		display_addr, sizeof(display_addr));

	if (selected >= 0 && selected < ctx->confirmed_count)
	{
		portpingprobe_confirmed_t *winner = &ctx->confirmed[selected];

		portpingprobe_result.valid = true;
		portpingprobe_result.has_target = ctx->landriver >= 0 &&
			ctx->landriver < net_numlandrivers && ctx->query != PORTPINGPROBE_QUERY_NONE;
		portpingprobe_result.resolution_failed = ctx->endpoint_count == 0;
		q_strlcpy(portpingprobe_result.connect_addr, ctx->connect_addr, sizeof(portpingprobe_result.connect_addr));
		portpingprobe_result.landriver = ctx->landriver;
		portpingprobe_result.target_addr = ctx->target_addr;
		portpingprobe_result.port_probes = ctx->port_probes;
		portpingprobe_result.responsive_ports = ctx->responsive_ports;
		portpingprobe_result.best_port = winner->port;
		portpingprobe_result.best_rtt = cand_min > 0.0 ? cand_min : winner->median_rtt;
		portpingprobe_result.best_jitter = winner->jitter;
		portpingprobe_result.best_replies = winner->replies;
		portpingprobe_result.has_socket = winner->socket != INVALID_SOCKET;
		portpingprobe_result.best_socket = winner->socket;
		winner->socket = INVALID_SOCKET;

		Con_DPrintf("Port probe completed for %s via %s: source port %d (paired rank #%d, gain %+.2f ms, %d/%d confirmation replies, %d responsive ports)\n",
			display_addr,
			net_landrivers[ctx->landriver].name,
			winner->port, selected + 1, mean_diff * 1000.0,
			winner->replies, ctx->port_probes, ctx->responsive_ports);

		if (!loss_recovery && mean_diff >= PORTPINGPROBE_MIN_RECONNECT_GAIN)
		{
			int best_ms = (int)((cand_min > 0.0 ? cand_min : winner->min_rtt) * 1000.0 + 0.5);
			int gain_ms = (int)(mean_diff * 1000.0 + 0.5);
			int cur_ms;
			if (gain_ms < 1)
				gain_ms = 1;
			cur_ms = best_ms + gain_ms;
			Con_Printf("Better route found - %d -> %d ms (-%d ms). Reconnecting...\n",
				cur_ms, best_ms, gain_ms);
		}
		else
		{
			Con_Printf("Better route found (port %d, %.0f ms). Reconnecting...\n",
				winner->port, (cand_min > 0.0 ? cand_min : winner->median_rtt) * 1000.0);
		}

		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_COMPLETED);
		Cbuf_AddText(va("connect \"%s\"\n", ctx->connect_addr));
	}
	else
	{
		Con_DPrintf("Port probe keeping current connection: %s\n",
			(keep_reason && keep_reason[0]) ? keep_reason : "current connection is already optimal");
		if (live_min > 0.0)
			Con_Printf("Port probe complete - current connection retained (%.0f ms).\n",
				live_min * 1000.0);
		else
			Con_Printf("Port probe complete - no meaningful improvement found.\n");

		NET_PortPingProbe_ClearResult();
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	}

	NET_PortPingProbe_FreeContext(ctx);
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	portpingprobe_last_percent = -1;
	portpingprobe_console_inline = false;
	portpingprobe_abort_quiet = false;
}

static void NET_PortPingProbe_StartPairingCandidate(portpingprobe_ctx_t *ctx, int cand_index)
{
	portpingprobe_paired_t *p = &ctx->pairing;
	int tried = p->candidates_tried + 1;

	memset(p, 0, sizeof(*p));
	p->active = true;
	p->cand_index = cand_index;
	p->candidates_tried = tried;
	p->next_send_time = NET_PortPingProbeTime();
	if (ctx->confirmed[cand_index].socket != INVALID_SOCKET)
		NET_PortPingProbeDrainSocket(ctx->landriver, ctx->confirmed[cand_index].socket);
	Con_DPrintf("Port probe starting paired verification on finalist %d (rank #%d, %d pairs)\n",
		ctx->confirmed[cand_index].port, cand_index + 1, PORTPINGPROBE_PAIRED_PROBES);
}

void NET_PortPingProbe_PollPairing(void)
{
	portpingprobe_ctx_t *ctx = portpingprobe_ctx;
	portpingprobe_paired_t *p;
	portpingprobe_confirmed_t *cand;
	double now;

	if (!ctx || !ctx->pairing.active)
		return;

	if (SDL_GetAtomicInt(&portpingprobe_abort_requested) ||
		NET_PortPingProbe_GetStatus() == PORTPINGPROBE_ABORT ||
		cls.state != ca_connected ||
		ctx->connect_gen != portpingprobe_conn_gen ||
		cls.netcon != ctx->origin_netcon ||
		!cls.netcon || cls.netcon->disconnected ||
		cls.netcon->socket == INVALID_SOCKET ||
		cls.netcon->landriver != ctx->baseline_landriver)
	{
		qboolean was_aborted = SDL_GetAtomicInt(&portpingprobe_abort_requested) != 0 ||
			NET_PortPingProbe_GetStatus() == PORTPINGPROBE_ABORT;
		qboolean quiet = portpingprobe_abort_quiet;

		NET_PortPingProbe_ReapFinishedContext();
		NET_PortPingProbe_ClearResult();
		if (was_aborted)
		{
			if (!quiet)
				Con_Printf("Port ping probe aborted\n");
		}
		else
		{
			Con_DPrintf("Port probe pairing cancelled after originating connection ended\n");
		}
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
		return;
	}

	p = &ctx->pairing;
	if (p->cand_index < 0 || p->cand_index >= ctx->confirmed_count)
	{
		NET_PortPingProbe_FinishMode1(ctx, -1, 0.0, 0.0, 0.0, false, "invalid pairing candidate");
		return;
	}
	cand = &ctx->confirmed[p->cand_index];
	if (cand->socket == INVALID_SOCKET)
	{
		NET_PortPingProbe_FinishMode1(ctx, -1, 0.0, 0.0, 0.0, false, "candidate socket unavailable");
		return;
	}

	now = NET_PortPingProbeTime();

	if (p->inflight)
	{
		byte recvbuf[1024];
		struct qsockaddr recvaddr;
		int ret;

		while ((ret = net_landrivers[ctx->landriver].Read(cand->socket,
			recvbuf, sizeof(recvbuf), &recvaddr)) > 0)
		{
			if (!p->cand_replied &&
				NET_PortPingProbeReplyValid(ctx->landriver, &ctx->target_addr,
					&recvaddr, recvbuf, ret, ctx->query,
					ctx->supports_challenge ? p->cand_challenge : NULL))
			{
				double rtt = NET_PortPingProbeTime() - p->sent_time;
				if (rtt < 0.0)
					rtt = 0.0;
				p->cand_rtt = rtt;
				p->cand_replied = true;
			}
		}

		now = NET_PortPingProbeTime();
		if (((p->live_replied || p->live_send_failed) &&
			 (p->cand_replied || p->cand_send_failed)) ||
			now >= p->deadline)
		{
			double gap;

			if (p->live_replied && p->live_replies < PORTPINGPROBE_PAIRED_PROBES)
				p->live_samples[p->live_replies++] = p->live_rtt;
			if (p->cand_replied && p->cand_replies < PORTPINGPROBE_PAIRED_PROBES)
				p->cand_samples[p->cand_replies++] = p->cand_rtt;
			if (p->live_replied && p->cand_replied && p->both_count < PORTPINGPROBE_PAIRED_PROBES)
				p->diff_samples[p->both_count++] = p->live_rtt - p->cand_rtt;

			if ((!p->live_replied && !p->live_send_failed && !ctx->baseline_supports_challenge) ||
				(!p->cand_replied && !p->cand_send_failed && !ctx->supports_challenge))
			{
				double cd = p->sent_time + PORTPINGPROBE_TIMEOUT_MAX;
				if (cd > p->cooldown_until)
					p->cooldown_until = cd;
			}

			p->inflight = false;
			p->pair_index++;
			p->local_retries = 0;
			ctx->random_state = ctx->random_state * 1664525u + 1013904223u;
			gap = PORTPINGPROBE_PAIRED_GAP_MIN +
				(double)((ctx->random_state >> 16) % PORTPINGPROBE_PAIRED_GAP_SPAN_MS) * 0.001;
			p->next_send_time = q_max(now + gap, p->cooldown_until);
		}
		else
		{
			return;
		}
	}

	if (p->pair_index >= PORTPINGPROBE_PAIRED_PROBES)
	{
		double live_min = 0.0;
		double cand_min = 0.0;
		double mean_diff = 0.0;
		qboolean loss_recovery = false;
		qboolean try_next = false;
		qboolean sustained_loss = NET_QSocketHasSustainedPacketLoss(cls.netcon,
			PORTPINGPROBE_SUSTAINED_LOSS_PCT, PORTPINGPROBE_SUSTAINED_LOSS_SAMPLES);
		int cur_loss = NET_QSocketGetPacketLoss(cls.netcon);
		char reason[256] = {0};

		if (NET_PortPingProbeEvaluatePaired(p, sustained_loss, cur_loss,
			&live_min, &cand_min, &mean_diff, &loss_recovery, &try_next,
			reason, sizeof(reason)))
		{
			NET_PortPingProbe_FinishMode1(ctx, p->cand_index, live_min, cand_min,
				mean_diff, loss_recovery, NULL);
			return;
		}

		if (try_next && p->candidates_tried < PORTPINGPROBE_PAIRED_MAX_CANDIDATES)
		{
			int next;
			for (next = p->cand_index + 1; next < ctx->confirmed_count; next++)
			{
				if (ctx->confirmed[next].socket != INVALID_SOCKET &&
					(p->cand_replies < p->live_replies ||
					 ctx->confirmed[next].jitter < cand->jitter))
				{
					Con_DPrintf("Port probe finalist %d rejected in paired test (%s); trying finalist %d\n",
						cand->port, reason, ctx->confirmed[next].port);
					NET_PortPingProbe_StartPairingCandidate(ctx, next);
					return;
				}
			}
		}

		NET_PortPingProbe_FinishMode1(ctx, -1, live_min, cand_min, mean_diff, false, reason);
		return;
	}

	if (now < p->next_send_time)
		return;

	{
		byte live_pkt[64];
		byte cand_pkt[64];
		int live_len;
		int cand_len;
		int written_first;
		int written_second;
		qboolean cand_first = (p->pair_index & 1) != 0;
		double timeout = ctx->adaptive_timeout > 0.0 ? ctx->adaptive_timeout : PORTPINGPROBE_TIMEOUT_MAX;

		NET_PortPingProbeDrainSocket(ctx->landriver, cand->socket);

		if (ctx->baseline_query == PORTPINGPROBE_QUERY_GETINFO)
		{
			if (ctx->baseline_supports_challenge)
				q_snprintf(p->live_challenge, sizeof(p->live_challenge), "bl%u", ++ctx->probe_token);
			else
				q_strlcpy(p->live_challenge, "p1", sizeof(p->live_challenge));
		}
		else
			p->live_challenge[0] = '\0';

		if (ctx->query == PORTPINGPROBE_QUERY_GETINFO)
		{
			if (ctx->supports_challenge)
				q_snprintf(p->cand_challenge, sizeof(p->cand_challenge), "bc%u", ++ctx->probe_token);
			else
				q_strlcpy(p->cand_challenge, "p1", sizeof(p->cand_challenge));
		}
		else
			p->cand_challenge[0] = '\0';

		live_len = NET_PortPingProbeBuildPacket(ctx, ctx->baseline_query,
			p->live_challenge[0] ? p->live_challenge : NULL, live_pkt, sizeof(live_pkt));
		cand_len = NET_PortPingProbeBuildPacket(ctx, ctx->query,
			p->cand_challenge[0] ? p->cand_challenge : NULL, cand_pkt, sizeof(cand_pkt));
		if (live_len <= 0 || cand_len <= 0)
		{
			p->pair_index++;
			p->next_send_time = now + PORTPINGPROBE_PAIRED_GAP_MIN;
			return;
		}

		p->live_replied = false;
		p->cand_replied = false;
		p->live_send_failed = false;
		p->cand_send_failed = false;
		p->sent_time = NET_PortPingProbeTime();

		if (!cand_first)
		{
			written_first = net_landrivers[ctx->baseline_landriver].Write(
				cls.netcon->socket, live_pkt, live_len, &ctx->baseline_target_addr);
			if (written_first == 0 && p->local_retries < PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES)
			{
				p->local_retries++;
				p->next_send_time = p->sent_time + 0.010;
				return;
			}
			written_second = net_landrivers[ctx->landriver].Write(
				cand->socket, cand_pkt, cand_len, &ctx->target_addr);
			p->live_send_failed = (written_first != live_len);
			p->cand_send_failed = (written_second != cand_len);
		}
		else
		{
			written_first = net_landrivers[ctx->landriver].Write(
				cand->socket, cand_pkt, cand_len, &ctx->target_addr);
			if (written_first == 0 && p->local_retries < PORTPINGPROBE_MAX_LOCAL_SEND_RETRIES)
			{
				p->local_retries++;
				p->next_send_time = p->sent_time + 0.010;
				return;
			}
			written_second = net_landrivers[ctx->baseline_landriver].Write(
				cls.netcon->socket, live_pkt, live_len, &ctx->baseline_target_addr);
			p->cand_send_failed = (written_first != cand_len);
			p->live_send_failed = (written_second != live_len);
		}

		p->local_retries = 0;
		if (p->live_send_failed && p->cand_send_failed)
		{
			p->pair_index++;
			p->next_send_time = p->sent_time + PORTPINGPROBE_PAIRED_GAP_MIN;
			return;
		}
		p->inflight = true;
		p->deadline = p->sent_time + timeout;
	}
}

qboolean NET_PortPingProbe_Start(const char *connect_addr, qboolean background)
{
	portpingprobe_ctx_t *ctx;
	char display_addr[MAX_SERVER_ADDRESS_LEN * 2];
	net_endpoint_t endpoint;
	net_host_kind_t address_kind = NET_HOST_DNS;
	char resolve_address[MAX_SERVER_ADDRESS_LEN + 16];
	int enabled_endpoints = 0;
	int num_probes;
	int port_probes;
	int control;
	int i;

	if (!connect_addr || !connect_addr[0] || !NET_PortPingProbe_IsEnabled())
		return false;

	/* Never overwrite an active or uncollected worker context. */
	if (portpingprobe_ctx)
	{
		if (SDL_GetAtomicInt(&portpingprobe_worker_running))
			return false;
		NET_PortPingProbe_ReapFinishedContext();
		NET_PortPingProbe_ClearResult();
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	}

	if (NET_PortPingProbe_GetStatus() != PORTPINGPROBE_IDLE)
		return false;

	if (NET_ParseEndpoint(connect_addr, net_hostport, &endpoint))
	{
		address_kind = endpoint.kind;
		endpoint.port_explicit = true;
		if (!NET_FormatEndpoint(&endpoint, true, resolve_address, sizeof(resolve_address)))
			return false;
	}
	else
	{
		q_strlcpy(resolve_address, connect_addr, sizeof(resolve_address));
	}

	for (i = 0; i < net_numlandrivers; i++)
	{
		if (net_landrivers[i].initialized && net_landrivers[i].GetAddrFromName &&
			NET_PortPingProbeLandriverMatchesHostKind(&net_landrivers[i], address_kind))
			enabled_endpoints++;
	}

	if (enabled_endpoints <= 0)
		return false;

	num_probes = CLAMP(1, (int)cl_portpingprobe_probes.value, 1000);
	port_probes = CLAMP(1, (int)cl_portpingprobe_port_probes.value, PORTPINGPROBE_MAX_PORT_PROBES);
	ctx = Z_Malloc(sizeof(*ctx));
	ctx->num_probes = num_probes;
	ctx->port_probes = port_probes;
	ctx->total_work = enabled_endpoints * PORTPINGPROBE_ENDPOINT_PROBES + num_probes +
		q_min(num_probes, PORTPINGPROBE_FINALISTS) * port_probes;
	ctx->delay_ms = cl_portpingprobe_delay.value > 0 ? (unsigned long)cl_portpingprobe_delay.value : 0;
	ctx->landriver = -1;
	ctx->background = background;
	ctx->worker_aborted = false;
	ctx->connect_gen = portpingprobe_conn_gen;
	ctx->origin_netcon = background ? cls.netcon : NULL;
	ctx->origin_landriver = -1;
	ctx->baseline_landriver = -1;
	ctx->adaptive_timeout = PORTPINGPROBE_TIMEOUT_MAX;
	ctx->address_kind = address_kind;
	memset(&ctx->target_addr, 0, sizeof(ctx->target_addr));
	control = BigLong(NETFLAG_CTL | ((int)sizeof(ctx->serverinfo_packet) & NETFLAG_LENGTH_MASK));
	memcpy(ctx->serverinfo_packet, &control, sizeof(control));
	ctx->serverinfo_packet[4] = CCREQ_SERVER_INFO;
	memcpy(ctx->serverinfo_packet + 5, "QUAKE", sizeof("QUAKE"));
	ctx->serverinfo_packet[5 + sizeof("QUAKE")] = NET_PROTOCOL_VERSION;
	ctx->query = PORTPINGPROBE_QUERY_NONE;
	ctx->supports_challenge = false;
	ctx->probe_token = 1;
	ctx->enabled_endpoint_count = enabled_endpoints;
	ctx->endpoint_count = 0;
	ctx->candidates = Z_Malloc(num_probes * sizeof(*ctx->candidates));
	ctx->responsive_ports = 0;
	ctx->finalist_count = 0;
	ctx->confirmed_count = 0;
	for (i = 0; i < PORTPINGPROBE_FINALISTS; i++)
		ctx->confirmed[i].socket = INVALID_SOCKET;
	ctx->best_port = 0;
	ctx->best_rtt = -1;
	ctx->best_min_rtt = -1;
	ctx->best_jitter = 0;
	ctx->best_replies = 0;
	ctx->best_socket = INVALID_SOCKET;
	q_strlcpy(ctx->connect_addr, connect_addr, sizeof(ctx->connect_addr));
	q_strlcpy(ctx->resolve_address, resolve_address, sizeof(ctx->resolve_address));
	ctx->thread = NULL;

	/* Reserve low ports, hostport, and active client port so probes do not collide. */
	for (i = 0; i < 1024; i++)
		NET_PortPingProbeMarkPortUsed(ctx, i);
	NET_PortPingProbeMarkPortUsed(ctx, net_hostport);
	if (background && cls.state == ca_connected && cls.netcon &&
		cls.netcon->driver == myDriverLevel && !cls.netcon->isvirtual &&
		!cls.netcon->disconnected &&
		cls.netcon->landriver >= 0 && cls.netcon->landriver < net_numlandrivers &&
		cls.netcon->socket != INVALID_SOCKET)
	{
		struct qsockaddr local_addr;
		ctx->origin_landriver = cls.netcon->landriver;
		if (net_landrivers[cls.netcon->landriver].GetSocketAddr(cls.netcon->socket, &local_addr) == 0)
		{
			int cur_port = net_landrivers[cls.netcon->landriver].GetSocketPort(&local_addr);
			if (cur_port > 0)
				NET_PortPingProbeMarkPortUsed(ctx, cur_port);
		}
	}

	/* Generate without replacement so every discovery probe covers a new port. */
	ctx->random_state = (unsigned int)(NET_PortPingProbeTime() * 1000000.0) ^ (unsigned int)(uintptr_t)ctx;
	for (i = 0; i < num_probes; i++)
	{
		ctx->candidates[i].port = NET_PortPingProbePickPort(ctx);
		ctx->candidates[i].discovery_rtt = -1;
		ctx->candidates[i].socket = INVALID_SOCKET;
	}

	NET_PortPingProbe_ClearResult();
	NET_PortPingProbe_ClearPendingSocket();
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_PROBING);
	SDL_SetAtomicInt(&portpingprobe_worker_running, 1);
	portpingprobe_abort_quiet = false;
	portpingprobe_last_percent = -1;
	portpingprobe_console_inline = false;

	ctx->log_debug = developer.value != 0;
	ctx->thread = SDL_CreateThread(NET_PortPingProbeWorker, "portpingprobe", ctx);
	if (!ctx->thread)
	{
		Con_Printf("NET_PortPingProbe_Start: failed to create worker thread\n");
		SDL_SetAtomicInt(&portpingprobe_worker_running, 0);
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
		NET_PortPingProbe_FreeContext(ctx);
		return false;
	}

	portpingprobe_ctx = ctx;
	NET_HostnameCache_FormatDetailedDisplay(connect_addr, net_hostport,
		display_addr, sizeof(display_addr));
	Con_Printf("Probing %s for best source port...\n", display_addr);
	Con_DPrintf("Port ping probe started for %s (%d unique ports, %d confirmation probes on up to %d finalists)\n",
		display_addr, num_probes, port_probes, PORTPINGPROBE_FINALISTS);
	return true;
}

void NET_PortPingProbe_Frame(void)
{
	qboolean aborted;
	portpingprobe_ctx_t *ctx = portpingprobe_ctx;
	int progress_percent;

	if (!ctx)
		return;

	if (SDL_GetAtomicInt(&portpingprobe_worker_running))
	{
		progress_percent = NET_PortPingProbe_GetProgress();
		if (progress_percent > 0 && progress_percent != portpingprobe_last_percent)
		{
			portpingprobe_last_percent = progress_percent;
			portpingprobe_console_inline = true;
			Con_SafePrintf("Port probe progress: ^g%d^g^m%%^m\r", progress_percent);
		}
		return;
	}

	if (ctx->pairing.active)
	{
		NET_PortPingProbe_PollPairing();
		return;
	}

	if (ctx->thread)
	{
		SDL_WaitThread(ctx->thread, NULL);
		ctx->thread = NULL;
	}

	aborted = ctx->worker_aborted ||
		SDL_GetAtomicInt(&portpingprobe_abort_requested) != 0 ||
		NET_PortPingProbe_GetStatus() == PORTPINGPROBE_ABORT;
	if (portpingprobe_console_inline)
	{
		Con_SafePrintf("\n");
		portpingprobe_console_inline = false;
	}

	NET_PortPingProbe_PrintLog(ctx);

	if (!aborted && ctx->background)
	{
		qboolean has_target = ctx->landriver >= 0 &&
			ctx->landriver < net_numlandrivers && ctx->query != PORTPINGPROBE_QUERY_NONE;

		if (cls.state != ca_connected ||
			ctx->connect_gen != portpingprobe_conn_gen ||
			cls.netcon != ctx->origin_netcon ||
			!cls.netcon || cls.netcon->disconnected ||
			cls.netcon->socket == INVALID_SOCKET)
		{
			portpingprobe_ctx = NULL;
			Con_DPrintf("Port probe completed after originating connection ended; discarding result\n");
			NET_PortPingProbe_ClearResult();
			SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
			NET_PortPingProbe_FreeContext(ctx);
			SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
			SDL_SetAtomicInt(&portpingprobe_progress, 0);
			portpingprobe_last_percent = -1;
			portpingprobe_console_inline = false;
			portpingprobe_abort_quiet = false;
			return;
		}

		if (!has_target)
		{
			NET_PortPingProbe_FinishMode1(ctx, -1, 0.0, 0.0, 0.0, false,
				"no stable network endpoint found");
			return;
		}

		if (ctx->confirmed_count <= 0)
		{
			NET_PortPingProbe_FinishMode1(ctx, -1, 0.0, 0.0, 0.0, false,
				"no reliable source port found");
			return;
		}

		if (ctx->baseline_landriver < 0 ||
			ctx->baseline_landriver >= net_numlandrivers ||
			ctx->baseline_query == PORTPINGPROBE_QUERY_NONE ||
			cls.netcon->landriver != ctx->baseline_landriver)
		{
			NET_PortPingProbe_FinishMode1(ctx, -1, 0.0, 0.0, 0.0, false,
				"live connection endpoint unavailable for paired comparison");
			return;
		}

		/* Keep portpingprobe_ctx alive for head-to-head paired verification so
		 * server tick timing cancels out before deciding whether to reconnect. */
		NET_PortPingProbe_StartPairingCandidate(ctx, 0);
		NET_PortPingProbe_PollPairing();
		return;
	}

	// Take ownership here so teardown paths won't race this cleanup.
	portpingprobe_ctx = NULL;

	if (!aborted)
	{
		char display_addr[MAX_SERVER_ADDRESS_LEN * 2];
		NET_HostnameCache_FormatDetailedDisplay(ctx->connect_addr, net_hostport,
			display_addr, sizeof(display_addr));
		portpingprobe_result.valid = true;
		portpingprobe_result.has_target = ctx->landriver >= 0 &&
			ctx->landriver < net_numlandrivers && ctx->query != PORTPINGPROBE_QUERY_NONE;
		portpingprobe_result.resolution_failed = ctx->endpoint_count == 0;
		q_strlcpy(portpingprobe_result.connect_addr, ctx->connect_addr, sizeof(portpingprobe_result.connect_addr));
		portpingprobe_result.landriver = ctx->landriver;
		portpingprobe_result.target_addr = ctx->target_addr;
		portpingprobe_result.port_probes = ctx->port_probes;
		portpingprobe_result.responsive_ports = ctx->responsive_ports;
		portpingprobe_result.best_port = ctx->best_port;
		portpingprobe_result.best_rtt = ctx->best_rtt;
		portpingprobe_result.best_jitter = ctx->best_jitter;
		portpingprobe_result.best_replies = ctx->best_replies;
		portpingprobe_result.has_socket = ctx->best_socket != INVALID_SOCKET;
		portpingprobe_result.best_socket = ctx->best_socket;
		ctx->best_socket = INVALID_SOCKET;

		if (!portpingprobe_result.resolution_failed &&
			!portpingprobe_result.has_target)
		{
			Con_DPrintf("Port probe completed: no stable network endpoint found; falling back to normal connection selection\n");
			Con_Printf("Port probe complete - falling back to default connection.\n");
		}
		else if (!portpingprobe_result.resolution_failed && ctx->best_port > 0)
		{
			Con_DPrintf("Port probe completed for %s via %s: source port %d, median %.2f ms, min %.2f ms, jitter %.2f ms (%d/%d replies, %d responsive ports)\n",
				display_addr,
				net_landrivers[ctx->landriver].name,
				ctx->best_port, ctx->best_rtt * 1000.0, ctx->best_min_rtt * 1000.0,
				ctx->best_jitter * 1000.0,
				ctx->best_replies, ctx->port_probes, ctx->responsive_ports);
			Con_Printf("Port probe complete - connecting via port %d (%.0f ms).\n",
				ctx->best_port, ctx->best_rtt * 1000.0);
		}
		else if (!portpingprobe_result.resolution_failed)
		{
			Con_DPrintf("Port probe completed for %s via %s: no stable source port found (%d responsive), falling back to OS-assigned source port\n",
				display_addr,
				net_landrivers[ctx->landriver].name, ctx->responsive_ports);
			Con_Printf("Port probe complete - falling back to default connection.\n");
		}

		/* Result is now populated and worker is joined; publish COMPLETED. */
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_COMPLETED);
		Cbuf_AddText(va("connect \"%s\"\n", ctx->connect_addr));
	}
	else
	{
		if (!portpingprobe_abort_quiet)
			Con_Printf("Port ping probe aborted\n");

		NET_PortPingProbe_ClearResult();
		SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	}

	NET_PortPingProbe_FreeContext(ctx);
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	portpingprobe_last_percent = -1;
	portpingprobe_console_inline = false;
	portpingprobe_abort_quiet = false;
}

static void NET_PortPingProbe_Shutdown(void)
{
	portpingprobe_ctx_t *ctx = portpingprobe_ctx;

	// Called during teardown, after normal frame pumping has stopped.
	NET_PortPingProbe_RequestAbort();
	portpingprobe_ctx = NULL;

	if (ctx)
	{
		if (ctx->thread)
		{
			SDL_WaitThread(ctx->thread, NULL);
			ctx->thread = NULL;
		}

		NET_PortPingProbe_FreeContext(ctx);
	}

	NET_PortPingProbe_ClearResult();
	NET_PortPingProbe_ClearPendingSocket();
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_worker_running, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	portpingprobe_last_percent = -1;
	portpingprobe_console_inline = false;
	portpingprobe_abort_quiet = false;
}

#ifdef BAN_TEST

static struct in_addr	banAddr;
static struct in_addr	banMask;

static void NET_Ban_f (void)
{
	char	addrStr [32];
	char	maskStr [32];
	void	(*print_fn)(const char *fmt, ...) FUNCP_PRINTF(1,2);

	if (cmd_source != src_client)
	{
		if (!sv.active)
		{
			Cmd_ForwardToServer ();
			return;
		}
		print_fn = Con_Printf;
	}
	else
	{
		if (pr_global_struct->deathmatch)
			return;
		print_fn = SV_ClientPrintf;
	}

	switch (Cmd_Argc ())
	{
	case 1:
		if (banAddr.s_addr != INADDR_ANY)
		{
			Q_strcpy(addrStr, inet_ntoa(banAddr));
			Q_strcpy(maskStr, inet_ntoa(banMask));
			print_fn("Banning %s [%s]\n", addrStr, maskStr);
		}
		else
			print_fn("Banning not active\n");
		break;

	case 2:
		if (q_strcasecmp(Cmd_Argv(1), "off") == 0)
			banAddr.s_addr = INADDR_ANY;
		else
			banAddr.s_addr = inet_addr(Cmd_Argv(1));
		banMask.s_addr = INADDR_NONE;
		break;

	case 3:
		banAddr.s_addr = inet_addr(Cmd_Argv(1));
		banMask.s_addr = inet_addr(Cmd_Argv(2));
		break;

	default:
		print_fn("BAN ip_address [mask]\n");
		break;
	}
}
#endif	// BAN_TEST


#define NET_RTO_INITIAL	0.35
#define NET_RTO_MIN		0.15
#define NET_RTO_MAX		1.00

static double Datagram_ReliableRTO (const qsocket_t *sock)
{
	double rto;
	unsigned int shift;

	if (sock->reliable_srtt > 0.0)
		rto = sock->reliable_srtt + q_max (0.05, 4.0 * sock->reliable_rttvar);
	else
		rto = NET_RTO_INITIAL;

	rto = CLAMP (NET_RTO_MIN, rto, NET_RTO_MAX);
	// the backoff persists across fragments: Karn's rule discards ambiguous
	// samples, so without it a link slower than the initial RTO would
	// retransmit every fragment and never get a sample to fix the estimate
	shift = q_min (sock->reliable_backoff, 3u);
	while (shift--)
		rto = q_min (rto * 2.0, NET_RTO_MAX);
	return rto;
}

static void Datagram_RecordAckRTT (qsocket_t *sock)
{
	if (sock->reliable_resends == 0 && net_time >= sock->lastSendTime)
	{
		double sample = CLAMP (0.001, net_time - sock->lastSendTime, NET_RTO_MAX);
		if (sock->reliable_srtt <= 0.0)
		{
			sock->reliable_srtt = sample;
			sock->reliable_rttvar = sample * 0.5;
		}
		else
		{
			double err = fabs (sample - sock->reliable_srtt);
			sock->reliable_rttvar = 0.75 * sock->reliable_rttvar + 0.25 * err;
			sock->reliable_srtt = 0.875 * sock->reliable_srtt + 0.125 * sample;
		}
		if (sock->lastSendWallTime > 0.0)
		{
			double wall_now = Sys_DoubleTime ();
			double wall_sample = wall_now - sock->lastSendWallTime;
			if (wall_sample >= 0.0 && wall_sample <= NET_RTO_MAX)
			{
				if (sock->reliable_rtt_bucket_start <= 0.0 || wall_now - sock->reliable_rtt_bucket_start >= 15.0)
				{
					if (sock->reliable_min_rtt_cur_time > 0.0 && wall_now - sock->reliable_min_rtt_cur_time < 30.0)
					{
						sock->reliable_min_rtt_prev = sock->reliable_min_rtt_cur;
						sock->reliable_min_rtt_prev_time = sock->reliable_min_rtt_cur_time;
					}
					else
					{
						sock->reliable_min_rtt_prev = 0.0;
						sock->reliable_min_rtt_prev_time = 0.0;
					}
					sock->reliable_min_rtt_cur = wall_sample;
					sock->reliable_min_rtt_cur_time = wall_now;
					sock->reliable_rtt_bucket_start = wall_now;
				}
				else if (sock->reliable_min_rtt_cur <= 0.0 || wall_sample < sock->reliable_min_rtt_cur)
				{
					sock->reliable_min_rtt_cur = wall_sample;
					sock->reliable_min_rtt_cur_time = wall_now;
				}
				sock->reliable_rtt_last_time = wall_now;
			}
		}
		sock->reliable_backoff = 0;
	}
	sock->reliable_resends = 0;
}

int Datagram_SendMessage (qsocket_t *sock, sizebuf_t *data)
{
	unsigned int	packetLen;
	unsigned int	dataLen;
	unsigned int	eom;
	int				ret;

#ifdef DEBUG
	if (data->cursize == 0)
		Sys_Error("Datagram_SendMessage: zero length message");

	if (data->cursize > NET_MAXMESSAGE)
		Sys_Error("Datagram_SendMessage: message too big: %u", data->cursize);

	if (sock->canSend == false)
		Sys_Error("SendMessage: called with canSend == false");
#endif

	Q_memcpy(sock->sendMessage, data->data, data->cursize);
	sock->sendMessageLength = data->cursize;

	sock->max_datagram = sock->pending_max_datagram;	//this can apply only at the start of a reliable, to avoid issues with acks if its resized later.

	if (data->cursize <= sock->max_datagram)
	{
		dataLen = data->cursize;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong(packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong(sock->sendSequence++);
	Q_memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	sock->canSend = false;

	ret = sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr);
	if (NETDIAG_SOCK(sock)) // woods #netgraph
	{
		NetDiag_Sent (NETDIAG_REL, packetLen, ret);
	}
	if (ret == -1)
		return -1;

	sock->lastSendTime = net_time;
	sock->lastSendWallTime = Sys_DoubleTime ();
	sock->reliable_resends = 0;
	packetsSent++;
	return 1;
}


static int SendMessageNext (qsocket_t *sock)
{
	unsigned int	packetLen;
	unsigned int	dataLen;
	unsigned int	eom;
	int				ret;

	if (sock->sendMessageLength <= sock->max_datagram)
	{
		dataLen = sock->sendMessageLength;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong(packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong(sock->sendSequence++);
	Q_memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	sock->sendNext = false;

	ret = sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr);
	if (NETDIAG_SOCK(sock)) // woods #netgraph
	{
		NetDiag_Sent (NETDIAG_REL, packetLen, ret);
	}
	if (ret == -1)
		return -1;

	sock->lastSendTime = net_time;
	sock->lastSendWallTime = Sys_DoubleTime ();
	sock->reliable_resends = 0;
	packetsSent++;
	return 1;
}


static int ReSendMessage (qsocket_t *sock)
{
	unsigned int	packetLen;
	unsigned int	dataLen;
	unsigned int	eom;
	int				ret;

	if (sock->sendMessageLength <= sock->max_datagram)
	{
		dataLen = sock->sendMessageLength;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong(packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong(sock->sendSequence - 1);
	Q_memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	ret = sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr);
	if (NETDIAG_SOCK(sock)) // woods #netgraph
	{
		NetDiag_Sent (NETDIAG_REL, packetLen, ret);
		if (ret == (int)packetLen)	// a resend that didn't go out isn't one
			NetDiag_Resent ();
	}
	// back off even when the write failed: otherwise the deadline stays expired
	// and the dedicated fast-IO wait would spin on it between ticks; the
	// message timeout still drops a peer that never becomes reachable
	sock->lastSendTime = net_time;
	if (sock->reliable_resends < 16)
		sock->reliable_resends++;
	if (sock->reliable_backoff < 3)
		sock->reliable_backoff++;
	if (ret == -1)
		return -1;

	packetsReSent++;
	return 1;
}


qboolean Datagram_CanSendMessage (qsocket_t *sock)
{
	if (sock->sendNext)
		SendMessageNext (sock);

	return sock->canSend;
}


qboolean Datagram_CanSendUnreliableMessage (qsocket_t *sock)
{
	return true;
}


int Datagram_SendUnreliableMessage (qsocket_t *sock, sizebuf_t *data)
{
	int	packetLen;
	int	ret;

#ifdef DEBUG
	if (data->cursize == 0)
		Sys_Error("Datagram_SendUnreliableMessage: zero length message");

	if (data->cursize > MAX_DATAGRAM)
		Sys_Error("Datagram_SendUnreliableMessage: message too big: %u", data->cursize);
#endif

	packetLen = NET_HEADERSIZE + data->cursize;

	packetBuffer.length = BigLong(packetLen | NETFLAG_UNRELIABLE);
	packetBuffer.sequence = BigLong(sock->unreliableSendSequence++);
	Q_memcpy (packetBuffer.data, data->data, data->cursize);

	ret = sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr);
	if (NETDIAG_SOCK(sock)) // woods #netgraph
	{
		NetDiag_Sent (NETDIAG_UNREL, packetLen, ret);
	}
	if (ret == -1)
		return -1;

	packetsSent++;
	return 1;
}

static void _Datagram_ServerControlPacket (sys_socket_t acceptsock, struct qsockaddr *clientaddr, byte *data, unsigned int length, size_t capacity);

#define MALFORMED_PACKET_LOG_LIMIT 8

//Keep enough detail to diagnose an interop problem without allowing
//unauthenticated UDP traffic to grow a -condebug log without bound.
static qboolean Datagram_RecordMalformedPacket (malformed_packet_reason_t reason, unsigned int first_value, unsigned int second_value)
{
	malformed_packet_sample_t sample;

	sample.valid = true;
	sample.reason = reason;
	sample.first_value = first_value;
	sample.second_value = second_value;

	if (!malformedPacketFirst.valid)
		malformedPacketFirst = sample;
	malformedPacketLatest = sample;

	if (malformedPacketCount < INT_MAX)
		malformedPacketCount++;

	if (malformedPacketCount <= MALFORMED_PACKET_LOG_LIMIT)
		return true;

	if (malformedPacketCount == MALFORMED_PACKET_LOG_LIMIT + 1)
		Con_DPrintf("Further malformed datagram messages suppressed; use net_stats for the total\n");

	return false;
}

//NETFLAG_LENGTH_MASK allows a declared length far larger than packetBuffer, so the
//header's length field must be reconciled against the datagram we actually read
//before anything indexes packetBuffer with it.
static qboolean Datagram_DecodePacketHeader (unsigned int received_length, unsigned int *packet_length, unsigned int *flags)
{
	unsigned int	header;
	unsigned int	declared_length;

	if (received_length < NET_HEADERSIZE)
	{
		shortPacketCount++;
		return false;
	}

	header = BigLong(packetBuffer.length);
	declared_length = header & NETFLAG_LENGTH_MASK;

	if (declared_length < NET_HEADERSIZE || declared_length != received_length)
	{
		if (Datagram_RecordMalformedPacket(MALFORMED_PACKET_LENGTH, declared_length, received_length))
			Con_DPrintf("Dropping datagram with invalid length (%u declared, %u received)\n",
				declared_length, received_length);
		return false;
	}

	*flags = header & (~NETFLAG_LENGTH_MASK);
	*packet_length = declared_length;
	return true;
}

qboolean Datagram_ProcessPacket(unsigned int received_length, qsocket_t *sock)
{
	unsigned int	flags;
	unsigned int	length;
	unsigned int	sequence;
	unsigned int	count;

	if (!Datagram_DecodePacketHeader(received_length, &length, &flags))
		return false;

	if (flags & NETFLAG_CTL)
		return false;	//should only be for OOB packets.

	sequence = BigLong(packetBuffer.sequence);
	packetsReceived++;

	if (flags & NETFLAG_UNRELIABLE)
	{
		count = 0;
		if (sequence < sock->unreliableReceiveSequence)
		{
			Con_DPrintf("Got a stale datagram\n");
			return false;
		}
		if (sequence != sock->unreliableReceiveSequence)
		{
			count = sequence - sock->unreliableReceiveSequence;
			droppedDatagrams += count;
		}
		NET_QSocketRecordUnreliableReceive(sock, count);
		if (count)
			Datagram_LogDroppedDatagrams(sock, count);
		sock->unreliableReceiveSequence = sequence + 1;

		length -= NET_HEADERSIZE;

		if (length > (unsigned int)net_message.maxsize)
		{	//is this even possible? maybe it will be in the future! either way, no sys_errors please.
			//NB: must be false, not -1 - the caller treats any non-zero return as
			//"net_message holds a packet to parse", and we never filled it.
			Con_Printf("Over-sized unreliable\n");
			return false;
		}
		SZ_Clear (&net_message);
		SZ_Write (&net_message, packetBuffer.data, length);

		unreliableMessagesReceived++;
		return true;	//parse the unreliable
	}

	if (flags & NETFLAG_ACK)
	{
		if (sequence != (sock->sendSequence - 1))
		{
			Con_DPrintf("Stale ACK received\n");
			return false;
		}
		if (sequence == sock->ackSequence)
		{
			sock->ackSequence++;
			if (sock->ackSequence != sock->sendSequence)
				Con_DPrintf("ack sequencing error\n");
		}
		else
		{
			Con_DPrintf("Duplicate ACK received\n");
			return false;
		}
		Datagram_RecordAckRTT (sock);
		sock->sendMessageLength -= sock->max_datagram;
		if (sock->sendMessageLength > 0)
		{
			memmove (sock->sendMessage, sock->sendMessage + sock->max_datagram, sock->sendMessageLength);
			sock->sendNext = true;
		}
		else
		{
			sock->sendMessageLength = 0;
			sock->canSend = true;
		}
		return false;
	}

	if (flags & NETFLAG_DATA)
	{
		packetBuffer.length = BigLong(NET_HEADERSIZE | NETFLAG_ACK);
		packetBuffer.sequence = BigLong(sequence);
		sfunc.Write (sock->socket, (byte *)&packetBuffer, NET_HEADERSIZE, &sock->addr);

		if (sequence != sock->receiveSequence)
		{
			receivedDuplicateCount++;
			return false;
		}
		sock->receiveSequence++;

		length -= NET_HEADERSIZE;

		if (flags & NETFLAG_EOM)
		{
			if (sock->receiveMessageLength + length > (unsigned int)net_message.maxsize)
			{	//false, not -1: net_message was not filled, so there is nothing to parse.
				Con_Printf("Over-sized reliable\n");
				return false;
			}
			SZ_Clear(&net_message);
			SZ_Write(&net_message, sock->receiveMessage, sock->receiveMessageLength);
			SZ_Write(&net_message, packetBuffer.data, length);
			sock->receiveMessageLength = 0;

			messagesReceived++;
			return true;	//parse this reliable!
		}

		if (sock->receiveMessageLength + length > sizeof(sock->receiveMessage))
		{	//false, not -1: net_message was not filled, so there is nothing to parse.
			Con_Printf("Over-sized reliable\n");
			return false;
		}
		Q_memcpy(sock->receiveMessage + sock->receiveMessageLength, packetBuffer.data, length);
		sock->receiveMessageLength += length;
		return false;	//still watiting for the eom
	}
	//unknown flags
	Con_DPrintf("Unknown packet flags\n");
	return false;
}

/*
sv_minping (from FTEQW, https://github.com/fte-team/fteqw): inbound datagrams from a
client whose qsocket has minping_delay > 0 are held before Datagram_ProcessPacket, so
acks, unreliables and reliables all arrive late together and stay in arrival order.
*/
#define MINPING_SMALL_CAPACITY	1500		// typical client packet; recycled through the free list
#define MINPING_MAX_FREE		64
#define MINPING_MAX_PACKETS		128		// per client
#define MINPING_MAX_BYTES		(256*1024)	// per client; a lone packet is always accepted

typedef struct minping_packet_s
{
	struct minping_packet_s	*next;
	double			due;
	unsigned int	length;
	unsigned int	capacity;
	byte			data[1];
} minping_packet_t;

static minping_packet_t *minping_free;
static int minping_numfree;

static minping_packet_t *Datagram_MinPingAlloc (unsigned int length)
{
	minping_packet_t *p;
	unsigned int capacity = q_max(length, MINPING_SMALL_CAPACITY);

	if (capacity == MINPING_SMALL_CAPACITY && minping_free)
	{
		p = minping_free;
		minping_free = p->next;
		minping_numfree--;
		return p;
	}
	p = (minping_packet_t *) malloc (offsetof(minping_packet_t, data) + capacity);
	if (p)
		p->capacity = capacity;
	return p;
}

static void Datagram_MinPingRecycle (minping_packet_t *p)
{
	if (p->capacity == MINPING_SMALL_CAPACITY && minping_numfree < MINPING_MAX_FREE)
	{
		p->next = minping_free;
		minping_free = p;
		minping_numfree++;
	}
	else
		free (p);
}

void Datagram_MinPingFreeQueue (qsocket_t *sock)
{
	minping_packet_t *p;

	while ((p = sock->minping_head))
	{
		sock->minping_head = p->next;
		Datagram_MinPingRecycle (p);
	}
	sock->minping_tail = NULL;
	sock->minping_count = 0;
	sock->minping_bytes = 0;
}

static void Datagram_MinPingFreeAll (void)
{
	qsocket_t *s;
	minping_packet_t *p;

	for (s = net_activeSockets; s; s = s->next)
		Datagram_MinPingFreeQueue (s);
	while ((p = minping_free))
	{
		minping_free = p->next;
		free (p);
	}
	minping_numfree = 0;
}

// Returns true if the packet in packetBuffer now belongs to the queue (or was dropped by it).
static qboolean Datagram_MinPingHoldPacket (qsocket_t *s, int length, qboolean force_hold)
{
	minping_packet_t *p;
	double due;

	if (!force_hold && s->minping_delay <= 0 && !s->minping_head)
		return false;	// nothing held: process directly
	if (s->minping_head && (s->minping_count >= MINPING_MAX_PACKETS ||
		s->minping_bytes + length > MINPING_MAX_BYTES))
	{	// flood: drop it, and back the delay off like FTEQW does
		s->minping_delay = q_max(0.0, s->minping_delay - 0.001);
		return true;
	}
	p = Datagram_MinPingAlloc ((unsigned int)length);
	if (!p)
		return true;

	due = net_time + q_max(0.0, s->minping_delay);
	if (s->minping_tail && due < s->minping_tail->due)
		due = s->minping_tail->due;	// a shrinking delay must not let a later packet overtake
	p->next = NULL;
	p->due = due;
	p->length = (unsigned int)length;
	memcpy (p->data, &packetBuffer, length);

	if (s->minping_tail)
		s->minping_tail->next = p;
	else
		s->minping_head = p;
	s->minping_tail = p;
	s->minping_count++;
	s->minping_bytes += length;
	return true;
}

static qboolean Datagram_MinPingHold (qsocket_t *s, int length)
{
	return Datagram_MinPingHoldPacket (s, length, false);
}

#define MINPING_MAX_SNAPSHOT 256
static void Datagram_MinPingRelease (void(*callback)(qsocket_t *))
{
	qsocket_t *list[MINPING_MAX_SNAPSHOT];
	qsocket_t *s;
	minping_packet_t *p;
	int n = 0, i;
	// NET_GetServerMessages and our own read loop iterate these globals; a callback
	// (rcon, client commands) may run NET_* code that changes them, so restore after each
	int saved_driverlevel = net_driverlevel;
	int saved_landriverlevel = net_landriverlevel;

	// callbacks can close sockets (relinking net_activeSockets), so snapshot first
	for (s = net_activeSockets; s && n < MINPING_MAX_SNAPSHOT; s = s->next)
	{
		if (s->minping_head && s->driver == myDriverLevel)	// net_driverlevel can be clobbered by callbacks
			list[n++] = s;
	}

	for (i = 0; i < n; i++)
	{
		s = list[i];
		while (!s->disconnected && s->isvirtual && (p = s->minping_head))
		{
			unsigned int length;

			if (s->minping_delay > 0 && p->due > net_time)
				break;
			// unlink before parsing: the callback may close s and free its queue
			s->minping_head = p->next;
			if (!s->minping_head)
				s->minping_tail = NULL;
			s->minping_count--;
			s->minping_bytes -= (int)p->length;

			length = p->length;
			memcpy (&packetBuffer, p->data, length);
			Datagram_MinPingRecycle (p);

			if (Datagram_ProcessPacket (length, s))
			{
				s->lastMessageTime = net_time;
				callback (s);
				net_driverlevel = saved_driverlevel;
				net_landriverlevel = saved_landriverlevel;
			}
		}
	}
}

static qboolean Datagram_IsSpawnedClientSocket (const qsocket_t *sock)
{
	int i;

	if (!svs.clients)
		return false;
	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && svs.clients[i].netconnection == sock)
			return svs.clients[i].spawned;
	}
	return false;
}

// Between-tick poll modes: SIGNON defers non-ACK traffic from spawned clients
// to the next tick; ACKONLY defers it for every client (changelevel harvest,
// where all clients still carry the old map's state).
#define DGRAM_POLL_NORMAL	0
#define DGRAM_POLL_SIGNON	1
#define DGRAM_POLL_ACKONLY	2

static qboolean Datagram_PollDefersSocket (const qsocket_t *s, int mode)
{
	if (mode == DGRAM_POLL_ACKONLY)
		return true;
	return mode == DGRAM_POLL_SIGNON && Datagram_IsSpawnedClientSocket (s);
}

// ACKONLY polls run mid-changelevel: connectionless requests (connect, rcon,
// status) and ICE traffic must not be dispatched there, so they're parked here
// and replayed, in arrival order, by the next normal or signon poll.
#define DGRAM_DEFER_MAX	64
typedef struct dgram_deferred_s
{
	struct dgram_deferred_s	*next;
	int		landriver;
	struct qsockaddr addr;
	int		length;
	byte	data[1];
} dgram_deferred_t;
static dgram_deferred_t *dgram_deferred_head;
static dgram_deferred_t *dgram_deferred_tail;
static int dgram_deferred_count;

static void Datagram_FreeDeferredPackets (void)
{
	dgram_deferred_t *p;

	while ((p = dgram_deferred_head))
	{
		dgram_deferred_head = p->next;
		free (p);
	}
	dgram_deferred_tail = NULL;
	dgram_deferred_count = 0;
}

static void Datagram_DeferPacket (int length, const struct qsockaddr *addr)
{
	dgram_deferred_t *d;

	if (dgram_deferred_count >= DGRAM_DEFER_MAX)
		return;	// overflow: drop it, the sender retries like any lost UDP request
	d = (dgram_deferred_t *) malloc (offsetof (dgram_deferred_t, data) + (size_t)length);
	if (!d)
		return;
	d->next = NULL;
	d->landriver = net_landriverlevel;
	d->addr = *addr;
	d->length = length;
	memcpy (d->data, &packetBuffer, (size_t)length);
	if (dgram_deferred_tail)
		dgram_deferred_tail->next = d;
	else
		dgram_deferred_head = d;
	dgram_deferred_tail = d;
	dgram_deferred_count++;
}

static void Datagram_DispatchUnclaimedPacket (sys_socket_t *sock, struct qsockaddr *addr, int length, void(*callback)(qsocket_t *))
{
	if (BigLong(packetBuffer.length) & NETFLAG_CTL)
	{
		_Datagram_ServerControlPacket(*sock, addr, (byte *)&packetBuffer, length, PACKET_BUFFER_PARSE_CAPACITY);
		//rcon can mess some stuff up...
		*sock = dfunc.listeningSock;
	}
	else
	{	//unmatched packet — try ICE (STUN/DTLS/SCTP)
		byte leadbyte = ((byte *)&packetBuffer)[0];
		if (leadbyte < 4 || (leadbyte >= 20 && leadbyte < 64))
			NQICE_ProcessPacket((byte *)&packetBuffer, length, addr, callback);
	}
}

static void Datagram_ReplayDeferredPackets (void(*callback)(qsocket_t *))
{
	int remaining = dgram_deferred_count;

	// Pop and free each packet before dispatching: a replayed rcon command may
	// longjmp via Host_Error/Host_EndGame or re-enter SV_SpawnServer (appending
	// new deferred packets to the tail without clobbering in-progress entries).
	while (remaining-- > 0 && dgram_deferred_head)
	{
		dgram_deferred_t *d = dgram_deferred_head;
		int landriver = d->landriver;
		struct qsockaddr addr = d->addr;
		int length = d->length;

		dgram_deferred_head = d->next;
		if (!dgram_deferred_head)
			dgram_deferred_tail = NULL;
		dgram_deferred_count--;

		memcpy (&packetBuffer, d->data, (size_t)length);
		free (d);

		net_landriverlevel = landriver;
		if (net_landriverlevel < net_numlandrivers && dfunc.initialized && dfunc.listeningSock != INVALID_SOCKET)
		{
			sys_socket_t sock = dfunc.listeningSock;
			Datagram_DispatchUnclaimedPacket (&sock, &addr, length, callback);
		}
	}
}

static void Datagram_GetAnyMessagesInternal (void(*callback)(qsocket_t *), int mode)
{
	qsocket_t *s, *next;
	struct qsockaddr addr;
	int length;

	if (mode != DGRAM_POLL_ACKONLY && dgram_deferred_count)
		Datagram_ReplayDeferredPackets (callback);
	if (mode == DGRAM_POLL_NORMAL)
		Datagram_MinPingRelease (callback);

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		sys_socket_t sock;
		if (!dfunc.initialized)
			continue;
		sock = dfunc.listeningSock;
		if (sock == INVALID_SOCKET)
			continue;

		while(1)
		{
			length = dfunc.Read(sock, (byte *)&packetBuffer, PACKET_BUFFER_RECV_SIZE, &addr);
			if (length == -1 || !length)
			{
				//no more packets, move on to the next.
				break;
			}

			if (length < 4)
				continue;

			if (BigLong(packetBuffer.length) & NETFLAG_CTL)
			{
				if (mode == DGRAM_POLL_ACKONLY)
				{
					Datagram_DeferPacket (length, &addr);
					continue;
				}
				Datagram_DispatchUnclaimedPacket (&sock, &addr, length, callback);
				if (sock == INVALID_SOCKET)
					break;
				continue;
			}

			//figure out which qsocket it was for
			for (s = net_activeSockets; s; s = s->next)
			{
				if (s->driver != myDriverLevel)
					continue;
				if (s->disconnected)
					continue;
				if (!s->isvirtual)
					continue;
				if (dfunc.AddrCompare(&addr, &s->addr) == 0)
				{
					if (Datagram_PollDefersSocket (s, mode))
					{
						unsigned int hdr = BigLong (packetBuffer.length);
						unsigned int flags = hdr & (~NETFLAG_LENGTH_MASK);
						// Between ticks, advance reliable ACKs immediately for spawned clients
						// (unless sv_minping is active) while deferring gameplay/reliable payloads
						// in FIFO order until the next normal server tick.
						if (s->minping_delay <= 0 && (flags & NETFLAG_ACK))
							Datagram_ProcessPacket (length, s);
						else
							Datagram_MinPingHoldPacket (s, length, true);
						break;
					}
					//sv_minping: hold it back instead (keeps FIFO order with anything already held)
					if (Datagram_MinPingHold(s, length))
						break;
					//okay, looks like this is us. try to process it, and if there's new data
					if (Datagram_ProcessPacket(length, s))
					{
						s->lastMessageTime = net_time;
						callback(s);	//the server needs to parse that packet.
					}
					//the address matched an active client either way — acks, stale
					//datagrams and duplicate reliables are already fully handled by
					//Datagram_ProcessPacket and must not leak into the ICE stack below.
					break;
				}
			}
			if (!s)
			{
				if (mode == DGRAM_POLL_ACKONLY)
					Datagram_DeferPacket (length, &addr);
				else
				{
					Datagram_DispatchUnclaimedPacket (&sock, &addr, length, callback);
					if (sock == INVALID_SOCKET)
						break;
				}
			}
		}
	}
	// packets that arrived during this poll may already be due (delay 0 = flush)
	if (mode == DGRAM_POLL_NORMAL)
		Datagram_MinPingRelease (callback);

	for (s = net_activeSockets; s; s = next)
	{
		next = s->next;
		if (s->driver != myDriverLevel)
			continue;
		if (!s->isvirtual)
			continue;

		if (s->sendNext)
			SendMessageNext (s);
		if (!s->canSend)
			if ((net_time - s->lastSendTime) > Datagram_ReliableRTO (s))
				ReSendMessage (s);

		if (Datagram_PollDefersSocket (s, mode))
			continue;

		if (net_time - s->lastMessageTime > ((!s->ackSequence)?net_connecttimeout.value:net_messagetimeout.value))
		{	//timed out, kick them
			//FIXME: add a proper challenge rather than assuming spoofers won't fake acks
			int i;
			for (i = 0; i < svs.maxclients; i++)
			{
				if (svs.clients[i].netconnection == s)
				{
					host_client = &svs.clients[i];
					SV_DropClient(false);
					break;
				}
			}
		}
	}
}

void Datagram_GetAnyMessages(void(*callback)(qsocket_t *))
{
	Datagram_GetAnyMessagesInternal (callback, DGRAM_POLL_NORMAL);
}

void Datagram_PumpSignonMessages(void(*callback)(qsocket_t *))
{
	Datagram_GetAnyMessagesInternal (callback, DGRAM_POLL_SIGNON);
}

void Datagram_PumpAcks(void(*callback)(qsocket_t *))
{
	Datagram_GetAnyMessagesInternal (callback, DGRAM_POLL_ACKONLY);
}

// True when an inter-tick wakeup would advance a reliable stream: a fragment
// is ready to go, or more fragments are queued behind the one in flight.
// A spawned client's lone in-flight fragment doesn't count; otherwise ordinary
// stat/frag reliables would keep the dedicated loop waking on every movement
// packet for no gain (its retransmit still runs at tick granularity).
qboolean Datagram_HasPendingReliable (void)
{
	qsocket_t *s;

	if (dgram_deferred_count > 0)
		return true;

	for (s = net_activeSockets; s; s = s->next)
	{
		if (s->driver != myDriverLevel || s->disconnected || !s->isvirtual)
			continue;
		if (s->sendNext)
			return true;
		if (!s->canSend && (s->sendMessageLength > s->max_datagram || !Datagram_IsSpawnedClientSocket (s)))
			return true;
	}
	return false;
}

qboolean Datagram_WaitForServerActivity (double timeout_seconds)
{
	fd_set readfds;
	struct timeval tv;
	sys_socket_t maxfd = 0;
	int sock_count = 0;
	int i, selected;
	qboolean rto_clamped = false;
	qsocket_t *s;

	if (timeout_seconds <= 0.0)
		return false;
	if (dgram_deferred_count > 0)
		return true;

	FD_ZERO (&readfds);
	for (i = 0; i < net_numlandrivers; i++)
	{
		sys_socket_t sock;
		if (!net_landrivers[i].initialized)
			continue;
		sock = net_landrivers[i].listeningSock;
		if (sock == INVALID_SOCKET)
			continue;
#ifndef _WIN32
		if (sock >= FD_SETSIZE)
		{
			sock_count = 0;
			break;
		}
		if (sock > maxfd)
			maxfd = sock;
#endif
		FD_SET (sock, &readfds);
		sock_count++;
	}

	if (sock_count == 0)
	{
		SDL_DelayNS ((Uint64)ceil (timeout_seconds * 1000000000.0));
		return false;
	}

	// Don't sleep past an in-flight reliable fragment's retransmit deadline.
	for (s = net_activeSockets; s; s = s->next)
	{
		if (s->driver != myDriverLevel || s->disconnected || !s->isvirtual)
			continue;
		if (s->sendNext)
			return true;
		if (!s->canSend)
		{
			double due = (s->lastSendTime + Datagram_ReliableRTO (s)) - net_time;
			if (due <= 0.0)
				return true;
			if (due < timeout_seconds)
			{
				timeout_seconds = due;
				rto_clamped = true;
			}
		}
	}

	tv.tv_sec = (long)timeout_seconds;
	tv.tv_usec = (int)((timeout_seconds - tv.tv_sec) * 1000000.0);
	if (tv.tv_sec == 0 && tv.tv_usec <= 0)
		tv.tv_usec = 1;

#ifdef _WIN32
	selected = selectsocket (0, &readfds, NULL, NULL, &tv);
#else
	selected = selectsocket ((int)(maxfd + 1), &readfds, NULL, NULL, &tv);
#endif
	if (selected > 0)
		return true;
	if (selected == 0 && rto_clamped)
		return true;
	return false;
}

int	Datagram_GetMessage (qsocket_t *sock)
{
	unsigned int	length;
	unsigned int	packetlength;
	unsigned int	flags;
	int				ret = 0;
	struct qsockaddr readaddr;
	unsigned int	sequence;
	unsigned int	count;
	unsigned int	rawlength;	// woods #netgraph

	if (!sock->canSend)
		if ((net_time - sock->lastSendTime) > Datagram_ReliableRTO (sock))
			ReSendMessage (sock);

	while (1)
	{
		length = (unsigned int) sfunc.Read(sock->socket, (byte *)&packetBuffer,
							PACKET_BUFFER_RECV_SIZE, &readaddr);

	//	if ((rand() & 255) > 220)
	//		continue;

		if (length == 0)
			break;

		if (length == (unsigned int)-1)
		{
			Con_Printf("Read error\n");
			return -1;
		}

		if (NET_PortPingProbe_TryConsumePairedLiveReply(sock, &readaddr, (const byte *)&packetBuffer, (int)length))
			continue;

		if (sfunc.AddrCompare(&readaddr, &sock->addr) != 0)
		{
 /* woods  (R00k)
			Con_DPrintf("Stray/Forged packet received\n");
			Con_DPrintf("Expected: %s\n", sfunc.AddrToString(&sock->addr, false));
			Con_DPrintf("Received: %s\n", sfunc.AddrToString(&readaddr, false));
#endif*/
			continue;
		}

		rawlength = length;	// woods #netgraph -- full datagram size, header included

		if (length < NET_HEADERSIZE)
		{
			if (NETDIAG_SOCK(sock)) // woods #netgraph
			{
				NetDiag_Received (NETDIAG_OTHER, rawlength);
				NetDiag_Short ();
			}
			shortPacketCount++;
			continue;
		}

		if (BigLong(packetBuffer.length) == 0xffffffff)
		{
			if (NETDIAG_SOCK(sock)) // woods #netgraph
				NetDiag_Received (NETDIAG_OTHER, rawlength);
			continue;	//some kind of lingering QW or DP response?
		}

		if (!Datagram_DecodePacketHeader(length, &packetlength, &flags))
		{
			if (NETDIAG_SOCK(sock)) // woods #netgraph
				NetDiag_Received (NETDIAG_OTHER, rawlength);
			continue;
		}
		length = packetlength;

		if (NETDIAG_SOCK(sock)) // woods #netgraph -- class by header flags; matched traffic counts even if rejected below
			NetDiag_Received ((flags & NETFLAG_CTL) ? NETDIAG_OTHER : (flags & NETFLAG_UNRELIABLE) ? NETDIAG_UNREL :
				(flags & NETFLAG_ACK) ? NETDIAG_ACK : (flags & NETFLAG_DATA) ? NETDIAG_REL : NETDIAG_OTHER, rawlength);

		if (flags & NETFLAG_CTL)
		{
			SZ_Clear (&net_message);
			SZ_Write (&net_message, (byte*)&packetBuffer + 4, length-4);
			MSG_BeginReading();
			switch(MSG_ReadByte())
			{
			case CCREP_RCON:
				Con_Printf("%s\n", MSG_ReadString());
				break;
			}
			continue;
		}

		sequence = BigLong(packetBuffer.sequence);
		packetsReceived++;

		if (flags & NETFLAG_UNRELIABLE)
		{
			count = 0;
			if (sequence < sock->unreliableReceiveSequence)
			{
				Con_DPrintf("Got a stale datagram\n");
				if (NETDIAG_SOCK(sock)) // woods #netgraph
					NetDiag_Stale ();
				continue;
			}
			if (sequence != sock->unreliableReceiveSequence)
			{
				count = sequence - sock->unreliableReceiveSequence;
				droppedDatagrams += count;
				Con_DPrintf("Dropped %u datagram(s) for %s\n", count, NET_QSocketGetOwnerString(sock)); // woods #droplog
				cl.packetloss = count; // woods #scrpl
				cl.pltotal = droppedDatagrams; // woods #scrpl
			}
			NET_QSocketRecordUnreliableReceive(sock, count);
			sock->unreliableReceiveSequence = sequence + 1;
			if (NETDIAG_SOCK(sock)) // woods #netgraph
				NetDiag_Arrival ((int)q_min (count, 0x7fffffffu));

			length -= NET_HEADERSIZE;

			SZ_Clear (&net_message);
			SZ_Write (&net_message, packetBuffer.data, length);

			ret = 2;
			break;
		}

		if (flags & NETFLAG_ACK)
		{
			if (sequence != (sock->sendSequence - 1))
			{
				Con_DPrintf("Stale ACK received\n");
				continue;
			}
			if (sequence == sock->ackSequence)
			{
				sock->ackSequence++;
				if (sock->ackSequence != sock->sendSequence)
					Con_DPrintf("ack sequencing error\n");
			}
			else
			{
				Con_DPrintf("Duplicate ACK received\n");
				continue;
			}
			Datagram_RecordAckRTT (sock);
			sock->sendMessageLength -= sock->max_datagram;
			if (sock->sendMessageLength > 0)
			{
				memmove (sock->sendMessage, sock->sendMessage + sock->max_datagram, sock->sendMessageLength);
				sock->sendNext = true;
			}
			else
			{
				sock->sendMessageLength = 0;
				sock->canSend = true;
			}
			continue;
		}

		if (flags & NETFLAG_DATA)
		{
			packetBuffer.length = BigLong(NET_HEADERSIZE | NETFLAG_ACK);
			packetBuffer.sequence = BigLong(sequence);
			{
				int ackret = sfunc.Write (sock->socket, (byte *)&packetBuffer, NET_HEADERSIZE, &readaddr);
				if (NETDIAG_SOCK(sock)) // woods #netgraph -- the ACK write itself is unchanged
					NetDiag_Sent (NETDIAG_ACK, NET_HEADERSIZE, ackret);
			}

			if (sequence != sock->receiveSequence)
			{
				if (NETDIAG_SOCK(sock)) // woods #netgraph
					NetDiag_Dup ();
				receivedDuplicateCount++;
				continue;
			}
			sock->receiveSequence++;

			length -= NET_HEADERSIZE;

			if (flags & NETFLAG_EOM)
			{
				if (sock->receiveMessageLength + length > (unsigned int)net_message.maxsize)
				{
					Con_Printf("Over-sized reliable\n");
					return -1;
				}
				SZ_Clear(&net_message);
				SZ_Write(&net_message, sock->receiveMessage, sock->receiveMessageLength);
				SZ_Write(&net_message, packetBuffer.data, length);
				sock->receiveMessageLength = 0;

				ret = 1;
				break;
			}

			if (sock->receiveMessageLength + length > sizeof(sock->receiveMessage))
			{
				Con_Printf("Over-sized reliable\n");
				return -1;
			}
			Q_memcpy(sock->receiveMessage + sock->receiveMessageLength, packetBuffer.data, length);
			sock->receiveMessageLength += length;
			continue;
		}
	}

	if (sock->sendNext)
		SendMessageNext (sock);

	return ret;
}


static void PrintStats(qsocket_t *s)
{
	Con_Printf("canSend = %4u   \n", s->canSend);
	Con_Printf("sendSeq = %4u   ", s->sendSequence);
	Con_Printf("recvSeq = %4u   \n", s->receiveSequence);
	Con_Printf("\n");
}

static void Datagram_PrintMalformedPacketSample (const char *label, const malformed_packet_sample_t *sample)
{
	switch (sample->reason)
	{
	case MALFORMED_PACKET_LENGTH:
		Con_Printf("%s = length mismatch (%u declared, %u received)\n",
			label, sample->first_value, sample->second_value);
		break;
	case MALFORMED_PACKET_CONTROL_CAPACITY:
		Con_Printf("%s = control capacity (%u length, %u capacity)\n",
			label, sample->first_value, sample->second_value);
		break;
	case MALFORMED_PACKET_TERMINATOR_HEADROOM:
		Con_Printf("%s = terminator headroom (%u length, %u capacity)\n",
			label, sample->first_value, sample->second_value);
		break;
	}
}

static void NET_Stats_f (void)
{
	qsocket_t	*s;

	if (Cmd_Argc () == 1)
	{
		Con_Printf("unreliable messages sent   = %i\n", unreliableMessagesSent);
		Con_Printf("unreliable messages recv   = %i\n", unreliableMessagesReceived);
		Con_Printf("reliable messages sent     = %i\n", messagesSent);
		Con_Printf("reliable messages received = %i\n", messagesReceived);
		Con_Printf("packetsSent                = %i\n", packetsSent);
		Con_Printf("packetsReSent              = %i\n", packetsReSent);
		Con_Printf("packetsReceived            = %i\n", packetsReceived);
		Con_Printf("receivedDuplicateCount     = %i\n", receivedDuplicateCount);
		Con_Printf("shortPacketCount           = %i\n", shortPacketCount);
		Con_Printf("malformedPacketCount       = %i\n", malformedPacketCount);
		if (malformedPacketFirst.valid)
		{
			Datagram_PrintMalformedPacketSample("malformedPacketFirst      ", &malformedPacketFirst);
			Datagram_PrintMalformedPacketSample("malformedPacketLatest     ", &malformedPacketLatest);
		}
		Con_Printf("droppedDatagrams           = %i\n", droppedDatagrams);
	}
	else if (Q_strcmp(Cmd_Argv(1), "*") == 0)
	{
		for (s = net_activeSockets; s; s = s->next)
			PrintStats(s);
		for (s = net_freeSockets; s; s = s->next)
			PrintStats(s);
	}
	else
	{
		for (s = net_activeSockets; s; s = s->next)
		{
			if (q_strcasecmp(Cmd_Argv(1), s->trueaddress) == 0 || q_strcasecmp(Cmd_Argv(1), s->maskedaddress) == 0)
				break;
		}

		if (s == NULL)
		{
			for (s = net_freeSockets; s; s = s->next)
			{
				if (q_strcasecmp(Cmd_Argv(1), s->trueaddress) == 0 || q_strcasecmp(Cmd_Argv(1), s->maskedaddress) == 0)
					break;
			}
		}

		if (s == NULL)
			return;

		PrintStats(s);
	}
}

// recognize ip:port (based on ProQuake)
static const char *Strip_Port (const char *host)
{
	static char	noport[MAX_SERVER_ADDRESS_LEN];
	net_endpoint_t endpoint;

	if (!host || !*host)
		return host;
	if (!NET_ParseEndpoint(host, net_hostport, &endpoint))
		return host;
	if (endpoint.port_explicit && endpoint.port != net_hostport)
	{
		net_hostport = endpoint.port;
		Con_SafePrintf("Port set to %d\n", net_hostport);
	}
	q_strlcpy(noport, endpoint.host, sizeof(noport));
	return noport;
}


static qboolean testInProgress = false;
static int		testPollCount;
static int		testDriver;
static sys_socket_t	testSocket;

static void Test_Poll (void *);
static PollProcedure	testPollProcedure = {NULL, 0.0, Test_Poll};

static void Test_Poll (void *unused)
{
	struct qsockaddr clientaddr;
	int		control;
	int		len;
	char	name[32];
	char	address[64];
	int		colors;
	int		frags;
	int		connectTime;

	net_landriverlevel = testDriver;

	while (1)
	{
		len = dfunc.Read (testSocket, net_message.data, net_message.maxsize, &clientaddr);
		if (len < (int) sizeof(int))
			break;

		net_message.cursize = len;

		MSG_BeginReading ();
		control = BigLong(*((int *)net_message.data));
		MSG_ReadLong();
		if (control == -1)
			break;
		if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
			break;
		if ((control & NETFLAG_LENGTH_MASK) != len)
			break;

		if (MSG_ReadByte() != CCREP_PLAYER_INFO)
		{	// anyone can send us this, so it mustn't be fatal (libretro tyrquake cb8e54f)
			Con_Printf("Unexpected response to Player Info request\n");
			break;
		}

		MSG_ReadByte(); /* playerNumber */
		q_strlcpy(name, MSG_ReadString(), sizeof(name));
		colors = MSG_ReadLong();
		frags = MSG_ReadLong();
		connectTime = MSG_ReadLong();
		q_strlcpy(address, MSG_ReadString(), sizeof(address));

		Con_Printf("%s\n  frags:%3i  colors:%d %d  time:%d\n  %s\n", name, frags, colors >> 4, colors & 0x0f, connectTime / 60, address);
	}

	testPollCount--;
	if (testPollCount)
	{
		SchedulePollProcedure(&testPollProcedure, 0.1);
	}
	else
	{
		dfunc.Close_Socket(testSocket);
		testInProgress = false;
	}
}

static void Test_f (void)
{
	const char	*host;
	size_t		n;
	size_t		maxusers = MAX_SCOREBOARD;
	struct qsockaddr sendaddr;

	if (testInProgress)
		return;

	host = Strip_Port (Cmd_Argv(1));

	if (host && hostCacheCount)
	{
		for (n = 0; n < hostCacheCount; n++)
		{
			if (q_strcasecmp (host, hostcache[n].name) == 0)
			{
				if (hostcache[n].driver != myDriverLevel)
					continue;
				net_landriverlevel = hostcache[n].ldriver;
				maxusers = hostcache[n].maxusers;
				Q_memcpy(&sendaddr, &hostcache[n].addr, sizeof(struct qsockaddr));
				break;
			}
		}

		if (n < hostCacheCount)
			goto JustDoIt;
	}

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;

		// see if we can resolve the host name
		if (dfunc.GetAddrFromName(host, &sendaddr) != -1)
			break;
	}

	if (net_landriverlevel == net_numlandrivers)
	{
		Con_Printf("Could not resolve %s\n", host);
		return;
	}

JustDoIt:
	testSocket = dfunc.Open_Socket(0);
	if (testSocket == INVALID_SOCKET)
		return;

	testInProgress = true;
	testPollCount = 20;
	testDriver = net_landriverlevel;

	for (n = 0; n < maxusers; n++)
	{
		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREQ_PLAYER_INFO);
		MSG_WriteByte(&net_message, n);
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (testSocket, net_message.data, net_message.cursize, &sendaddr);
	}
	SZ_Clear(&net_message);
	SchedulePollProcedure(&testPollProcedure, 0.1);
}


static qboolean test2InProgress = false;
static int		test2Driver;
static sys_socket_t	test2Socket;

static void Test2_Poll (void *);
static PollProcedure	test2PollProcedure = {NULL, 0.0, Test2_Poll};

static void Test2_Poll (void *unused)
{
	struct qsockaddr clientaddr;
	int		control;
	int		len;
	char	name[256];
	char	value[256];

	net_landriverlevel = test2Driver;
	name[0] = 0;

	len = dfunc.Read (test2Socket, net_message.data, net_message.maxsize, &clientaddr);
	if (len < (int) sizeof(int))
		goto Reschedule;

	net_message.cursize = len;

	MSG_BeginReading ();
	control = BigLong(*((int *)net_message.data));
	MSG_ReadLong();
	if (control == -1)
		goto Error;
	if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
		goto Error;
	if ((control & NETFLAG_LENGTH_MASK) != len)
		goto Error;

	if (MSG_ReadByte() != CCREP_RULE_INFO)
		goto Error;

	q_strlcpy(name, MSG_ReadString(), sizeof(name));
	if (name[0] == 0)
		goto Done;
	q_strlcpy(value, MSG_ReadString(), sizeof(value));

	Con_Printf("%-16.16s  %-16.16s\n", name, value);

	SZ_Clear(&net_message);
	// save space for the header, filled in later
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_RULE_INFO);
	MSG_WriteString(&net_message, name);
	*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (test2Socket, net_message.data, net_message.cursize, &clientaddr);
	SZ_Clear(&net_message);

Reschedule:
	SchedulePollProcedure(&test2PollProcedure, 0.05);
	return;

Error:
	Con_Printf("Unexpected response to Rule Info request\n");
Done:
	dfunc.Close_Socket(test2Socket);
	test2InProgress = false;
	return;
}

static void Test2_f (void)
{
	const char	*host;
	size_t		n;
	struct qsockaddr sendaddr;

	if (test2InProgress)
		return;

	host = Strip_Port (Cmd_Argv(1));

	if (host && hostCacheCount)
	{
		for (n = 0; n < hostCacheCount; n++)
		{
			if (q_strcasecmp (host, hostcache[n].name) == 0)
			{
				if (hostcache[n].driver != myDriverLevel)
					continue;
				net_landriverlevel = hostcache[n].ldriver;
				Q_memcpy(&sendaddr, &hostcache[n].addr, sizeof(struct qsockaddr));
				break;
			}
		}

		if (n < hostCacheCount)
			goto JustDoIt;
	}

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;

		// see if we can resolve the host name
		if (dfunc.GetAddrFromName(host, &sendaddr) != -1)
			break;
	}

	if (net_landriverlevel == net_numlandrivers)
	{
		Con_Printf("Could not resolve %s\n", host);
		return;
	}

JustDoIt:
	test2Socket = dfunc.Open_Socket(0);
	if (test2Socket == INVALID_SOCKET)
		return;

	test2InProgress = true;
	test2Driver = net_landriverlevel;

	SZ_Clear(&net_message);
	// save space for the header, filled in later
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_RULE_INFO);
	MSG_WriteString(&net_message, "");
	*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (test2Socket, net_message.data, net_message.cursize, &sendaddr);
	SZ_Clear(&net_message);
	SchedulePollProcedure(&test2PollProcedure, 0.05);
}

/* woods #remotecmd -- does the current connection match rcon_address? NQ
 * servers move each client to a private port, so compare the control
 * endpoint we originally dialled as well as the live address. */
static qboolean NET_Rcon_BoundToConnection (qsocket_t *sock)
{
	struct qsockaddr bound, control;

	if (!sfunc.GetAddrFromName || !sfunc.AddrCompare)
		return false;
	if (sfunc.GetAddrFromName (rcon_address.string, &bound) != 0)
	{
		Con_Printf ("rcon: couldn't resolve rcon_address \"%s\"\n", rcon_address.string);
		return false;
	}
	if (sfunc.AddrCompare (&bound, &sock->addr) == 0)
		return true;
	if (sock->resolvedaddress[0] &&
		sfunc.GetAddrFromName (sock->resolvedaddress, &control) == 0 &&
		sfunc.AddrCompare (&bound, &control) == 0)
		return true;

	Con_Printf ("rcon: not connected to rcon_address \"%s\"\n", rcon_address.string);
	return false;
}

void NET_Rcon_f(void)
{
	qsocket_t *sock = cls.netcon;

	// woods #remotecmd -- rcon sends rcon_password to the connected server in
	// plaintext, so a server or its CSQC must never be able to trigger it
	if (Cmd_IsUntrusted ())
	{
		Con_Printf ("rcon: blocked a command from the server\n");
		return;
	}

	if (!sock || !net_drivers[sock->driver].initialized || net_drivers[sock->driver].SendUnreliableMessage != Datagram_SendUnreliableMessage)
		return;	//not dgram. probably loopback. just use the proper command or something.

	if (rcon_address.string[0] && !NET_Rcon_BoundToConnection (sock))
		return;

	SZ_Clear(&net_message);
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_RCON);
	MSG_WriteString(&net_message, rcon_password.string);
	MSG_WriteString(&net_message, Cmd_Args());

	*(int*)net_message.data = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));

	if (sfunc.Write (sock->socket, net_message.data, net_message.cursize, &sock->addr) == -1)
		return;
}

int Datagram_Init (void)
{
	int	i, num_inited;
	sys_socket_t	csock;

#ifdef BAN_TEST
	banAddr.s_addr = INADDR_ANY;
	banMask.s_addr = INADDR_NONE;
#endif
	myDriverLevel = net_driverlevel;

	Cmd_AddCommand ("net_stats", NET_Stats_f);

	Cvar_RegisterVariable(&rcon_address);	// woods #remotecmd
	Cvar_SetCompletion(&rcon_address, &Con_ServerHistory_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable(&cl_portpingprobe_enable);
	Cvar_RegisterVariable(&cl_portpingprobe_probes);
	Cvar_RegisterVariable(&cl_portpingprobe_port_probes);
	Cvar_RegisterVariable(&cl_portpingprobe_delay);
	Cvar_SetCompletion(&cl_portpingprobe_enable, cl_portpingprobe_enable_completion);
	Cvar_SetCompletion(&cl_portpingprobe_probes, cl_portpingprobe_probes_completion);
	Cvar_SetCompletion(&cl_portpingprobe_port_probes, cl_portpingprobe_port_probes_completion);
	Cvar_SetCompletion(&cl_portpingprobe_delay, cl_portpingprobe_delay_completion);
	Cvar_SetCallback(&cl_portpingprobe_enable, cl_portpingprobe_enable_changed);
	Cvar_SetCallback(&cl_portpingprobe_probes, cl_portpingprobe_probes_changed);
	Cvar_SetCallback(&cl_portpingprobe_port_probes, cl_portpingprobe_port_probes_changed);
	Cvar_SetCallback(&cl_portpingprobe_delay, cl_portpingprobe_delay_changed);
	SDL_SetAtomicInt(&portpingprobe_status, PORTPINGPROBE_IDLE);
	SDL_SetAtomicInt(&portpingprobe_abort_requested, 0);
	SDL_SetAtomicInt(&portpingprobe_worker_running, 0);
	SDL_SetAtomicInt(&portpingprobe_progress, 0);
	NET_PortPingProbe_ClearResult();
	NET_PortPingProbe_ClearPendingSocket();

	if (safemode || COM_CheckParm("-nolan"))
		return -1;

	num_inited = 0;
	for (i = 0; i < net_numlandrivers; i++)
	{
		csock = net_landrivers[i].Init ();
		if (csock == INVALID_SOCKET)
			continue;
		net_landrivers[i].initialized = true;
		net_landrivers[i].controlSock = csock;
		net_landrivers[i].listeningSock = INVALID_SOCKET;
		num_inited++;
	}

	if (num_inited == 0)
		return -1;

#ifdef BAN_TEST
	Cmd_AddCommand_ClientCommand ("ban", NET_Ban_f);
#endif
	Cmd_AddCommand ("test", Test_f);
	Cmd_AddCommand ("test2", Test2_f);
	Cmd_AddCommand ("rcon", NET_Rcon_f);

	return 0;
}


void Datagram_Shutdown (void)
{
	int i;

	NET_DatagramConnectCancel();
	Datagram_ConnectResolverShutdown();
	NET_PortPingProbe_Shutdown();
	Datagram_Listen(false);
	Datagram_MinPingFreeAll();
	Datagram_FreeDeferredPackets();

//
// shutdown the lan drivers
//
	for (i = 0; i < net_numlandrivers; i++)
	{
		if (net_landrivers[i].initialized)
		{
			net_landrivers[i].Shutdown ();
			net_landrivers[i].initialized = false;
		}
	}
}


void Datagram_Close (qsocket_t *sock)
{
	if (sock->isvirtual)
	{
		sock->isvirtual = false;
		sock->socket = INVALID_SOCKET;
	}
	else
		sfunc.Close_Socket(sock->socket);
}


void Datagram_Listen (qboolean state)
{
	qsocket_t *s;
	int i;
	islistening = false;

	heartbeat_time = 0;	//reset it
	if (heartbeatctx)
	{	//clean up, might block oh well.
		SDL_WaitThread(heartbeatctx->thread, NULL);
		Z_Free(heartbeatctx);
		heartbeatctx = NULL;
	}

	NQICE_UnshareGameSockets();	//invalidate before sockets change

	for (i = 0; i < net_numlandrivers; i++)
	{
		if (net_landrivers[i].initialized)
		{
			net_landrivers[i].listeningSock = net_landrivers[i].Listen (state);
			if (net_landrivers[i].listeningSock != INVALID_SOCKET)
			{
				islistening = true;
				NQICE_ShareGameSocket(net_landrivers[i].listeningSock);
			}

			for (s = net_activeSockets; s; s = s->next)
			{
				if (s->isvirtual)
				{
					Datagram_MinPingFreeQueue (s);	// held packets can never be released now
					s->isvirtual = false;
					s->socket = INVALID_SOCKET;
				}
			}
		}
	}
	if (state && !islistening)
	{
		if (isDedicated)
			Sys_Error("Unable to open any listening sockets\n");
		Con_Warning("Unable to open any listening sockets\n");
	}
}

static struct qsockaddr rcon_response_address;
static sys_socket_t rcon_response_socket;
static sys_socket_t rcon_response_landriver;
void Datagram_Rcon_Flush(const char *text)
{
	sizebuf_t msg;
	// The redirect buffer can contain 8191 text bytes. Reserve the control
	// header, response opcode, and trailing NUL in addition to that payload.
	byte buffer[CON_REDIRECT_BUFFER_SIZE + sizeof(int) + 2];
	msg.data = buffer;
	msg.maxsize = sizeof(buffer);
	msg.allowoverflow = true;
	SZ_Clear(&msg);
	// save space for the header, filled in later
	MSG_WriteLong(&msg, 0);
	MSG_WriteByte(&msg, CCREP_RCON);
	MSG_WriteString(&msg, text);
	if (msg.overflowed)
		return;
	*((int *)msg.data) = BigLong(NETFLAG_CTL | (msg.cursize & NETFLAG_LENGTH_MASK));
	net_landrivers[rcon_response_landriver].Write (rcon_response_socket, msg.data, msg.cursize, &rcon_response_address);
}
void Datagram_GenerateGetInfoString(char *out, size_t outsize)
{
	const char *gamedir = COM_GetGameNames(false);
	size_t ofs = 0;
	int i;
	unsigned int numclients = 0, numbots = 0;

	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active)
		{
			numclients++;
			if (!svs.clients[i].netconnection)
				numbots++;
		}
	}

	*out = 0;

	COM_Parse(com_protocolname.string);
	if (*com_token)	//the master server needs this. This tells the master which game we should be listed as.
		{q_snprintf(out+ofs, outsize-ofs, "\\gamename\\%s", com_token); ofs += strlen(out+ofs);}

	q_snprintf(out+ofs, outsize-ofs, "\\protocol\\3n"); ofs += strlen(out+ofs);
		//w: quakeworld
		//n: netquake
		//d: darkplaces
		//x: remaster
		//r: qwfwd proxy ('prx' infokey)
		//t: qtv

	q_snprintf(out+ofs, outsize-ofs, "\\ver\\"ENGINE_NAME_AND_VER); ofs += strlen(out+ofs);
	q_snprintf(out+ofs, outsize-ofs, "\\nqprotocol\\%u", sv.protocol); ofs += strlen(out+ofs);	//silly nqness

	if (*gamedir)
		{q_snprintf(out+ofs, outsize-ofs, "\\modname\\%s", gamedir); ofs += strlen(out+ofs);}
	if (*sv.name)
		{q_snprintf(out+ofs, outsize-ofs, "\\mapname\\%s", sv.name); ofs += strlen(out+ofs);}
	if (*deathmatch.string)
		{q_snprintf(out+ofs, outsize-ofs, "\\deathmatch\\%s", deathmatch.string); ofs += strlen(out+ofs);}
	if (*teamplay.string)
		{q_snprintf(out+ofs, outsize-ofs, "\\teamplay\\%s", teamplay.string); ofs += strlen(out+ofs);}
	if (*hostname.string)
		{q_snprintf(out+ofs, outsize-ofs, "\\hostname\\%s", hostname.string); ofs += strlen(out+ofs);}
	q_snprintf(out+ofs, outsize-ofs, "\\clients\\%u", numclients); ofs += strlen(out+ofs);
	if (numbots)
		{q_snprintf(out+ofs, outsize-ofs, "\\bots\\%u", numbots); ofs += strlen(out+ofs);}
	q_snprintf(out+ofs, outsize-ofs, "\\sv_maxclients\\%i", svs.maxclients); ofs += strlen(out+ofs);
	if (*NQICE_GetWsAddr())
		{q_snprintf(out+ofs, outsize-ofs, "\\*wsaddr\\%s", NQICE_GetWsAddr()); ofs += strlen(out+ofs);}
	if (*NQICE_GetFingerprint())
		{q_snprintf(out+ofs, outsize-ofs, "\\*fp\\%s", NQICE_GetFingerprint()); ofs += strlen(out+ofs);}

	// append QC-set serverinfo keys (e.g. "serverinfo mod crmod7"),
	// skipping any that are already present from the hardcoded fields above.
	{
		const char *p = svs.serverinfo;
		while (*p == '\\')
		{
			const char *keystart, *keyend, *valstart, *valend;
			char keybuf[64], tmp[64];

			if (ofs >= outsize)
				break;

			p++;
			keystart = p;
			while (*p && *p != '\\') p++;
			keyend = p;
			if (*p == '\\') p++;
			valstart = p;
			while (*p && *p != '\\') p++;
			valend = p;

			// only append if this key isn't already in the output
			{
				size_t kl = keyend - keystart;
				if (kl >= sizeof(keybuf)) kl = sizeof(keybuf) - 1;
				memcpy(keybuf, keystart, kl); keybuf[kl] = 0;
			}
			if (!*Info_GetKey(out, keybuf, tmp, sizeof(tmp)))
			{
				size_t vl = valend - valstart;
				q_snprintf(out+ofs, outsize-ofs, "\\%s\\", keybuf); ofs += strlen(out+ofs);
				if (ofs >= outsize)
					break;
				if (vl > outsize-ofs-1) vl = outsize-ofs-1;
				memcpy(out+ofs, valstart, vl); ofs += vl; out[ofs] = 0;
			}
		}
	}
}

/*find the next key/value pair in a \key\value info string after prevkey.
  pass "" for prevkey to get the first pair. returns false when no more keys.*/
qboolean Info_FindNextKey(const char *info, const char *prevkey, char *outkey, size_t outkeysize, char *outval, size_t outvalsize)
{
	const char *p = info;
	qboolean found_prev = (!*prevkey);	/*empty prevkey = start from beginning*/

	*outkey = 0;
	*outval = 0;

	while (*p == '\\')
	{
		const char *keystart, *keyend, *valstart, *valend;

		p++;	/*skip leading backslash*/
		keystart = p;
		while (*p && *p != '\\')
			p++;
		keyend = p;
		if (*p == '\\')
			p++;
		valstart = p;
		while (*p && *p != '\\')
			p++;
		valend = p;

		if (found_prev)
		{
			size_t kl = keyend - keystart;
			size_t vl = valend - valstart;
			if (kl >= outkeysize) kl = outkeysize - 1;
			if (vl >= outvalsize) vl = outvalsize - 1;
			memcpy(outkey, keystart, kl); outkey[kl] = 0;
			memcpy(outval, valstart, vl); outval[vl] = 0;
			return true;
		}

		if ((size_t)(keyend - keystart) == strlen(prevkey) && !strncmp(keystart, prevkey, keyend - keystart))
			found_prev = true;
	}
	return false;
}

//send context for ICE UDP signaling callback — set before calling SVC_ICE_Offer/Candidate
static sys_socket_t _ice_send_sock;
static struct qsockaddr *_ice_send_addr;
static void _Datagram_ICE_SendPacket(const void *data, int len)
{
	if (BrokerDTLS_IsAuthenticated())
	{	//response goes back encrypted through the DTLS session
		BrokerDTLS_Send(data, len);
		return;
	}
	dfunc.Write(_ice_send_sock, (byte *)data, len, _ice_send_addr);
}

//called by BrokerDTLS to process decrypted connectionless packets
void _Datagram_BrokerPacket(byte *data, unsigned int length, size_t capacity, sys_socket_t sock, struct qsockaddr *addr)
{
	_Datagram_ServerControlPacket(sock, addr, data, length, capacity);
}

// capacity includes caller-owned terminator headroom. Text packets are dropped
// unless data[length] is inside that allocation; they are never truncated.
static void _Datagram_ServerControlPacket (sys_socket_t acceptsock, struct qsockaddr *clientaddr, byte *data, unsigned int length, size_t capacity)
{
	struct qsockaddr newaddr;
	qsocket_t	*sock;
	qsocket_t	*s;
	int			command;
	int			control;
	int			ret;
	int plnum;
	int mod, /*mod_ver, mod_flags,*/ mod_passwd;	//proquake extensions

	if (length < sizeof(control))
		return;
	if ((size_t)length > capacity)
	{
		if (Datagram_RecordMalformedPacket(MALFORMED_PACKET_CONTROL_CAPACITY, length, (unsigned int)capacity))
			Con_DPrintf("Dropping control packet larger than its input buffer\n");
		return;
	}

	memcpy(&control, data, sizeof(control));	//data may be unaligned (dtls scratch buffer)
	control = BigLong(control);
	if (control == -1)
	{
		if (!sv_public.value)
			return;
		if ((size_t)length >= capacity)
		{
			if (Datagram_RecordMalformedPacket(MALFORMED_PACKET_TERMINATOR_HEADROOM, length, (unsigned int)capacity))
				Con_DPrintf("Dropping connectionless packet without terminator headroom\n");
			return;
		}
		data[length] = 0;
		Cmd_TokenizeString((char*)data+4);
		if (!strcmp(Cmd_Argv(0), "getinfo") || !strcmp(Cmd_Argv(0), "getstatus"))
		{	//master, as well as other clients, may send us one of these two packets to get our serverinfo data
			//masters only really need gamename and player counts. actual clients might want player names too.
			qboolean full = !strcmp(Cmd_Argv(0), "getstatus");
			char cookie[128];
			const char *s = Cmd_Args();
			int i;
			size_t j;
			if (!s) s = "";
			q_strlcpy(cookie, s, sizeof(cookie));

			SZ_Clear(&net_message);
			MSG_WriteLong(&net_message, -1);
			MSG_WriteString(&net_message, full?"statusResponse\n":"infoResponse\n");net_message.cursize--;

			//kinda evil, but oh well, just write it directly.
			Datagram_GenerateGetInfoString((char*)net_message.data+net_message.cursize, net_message.maxsize - net_message.cursize);
			net_message.cursize += strlen((char*)net_message.data+net_message.cursize);

			if (*cookie)
				{MSG_WriteString(&net_message, va("\\challenge\\%s", cookie));net_message.cursize--;}

			if (full)
			{
				for (i = 0; i < svs.maxclients; i++)
				{
					if (svs.clients[i].active)
					{
						float total = 0;
						for (j = 0; j < NUM_PING_TIMES; j++)
							total+=svs.clients[i].ping_times[j];
						total /= NUM_PING_TIMES;
						total *= 1000;	//put it in ms

						MSG_WriteString(&net_message, va("\n%i %i %i_%i \"%s\"",
							svs.clients[i].old_frags, (int)total, svs.clients[i].colors&15, svs.clients[i].colors>>4, svs.clients[i].name
						));net_message.cursize--;
					}
				}
			}

			dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
			SZ_Clear(&net_message);
		}
		else if (!strcmp(Cmd_Argv(0), "ice_offer") || !strcmp(Cmd_Argv(0), "ice_ccand"))
		{	//broker-to-server ICE signaling for /udp/IP:Port browser connections
			//broker format: "command <args>\n<payload>" — separated by \n, not \0
			//parse manually because Cmd_TokenizeString mangles some token values
			const char *line = (const char *)data+4;
			const char *nl = strchr(line, '\n');
			const char *payload = (nl && nl < (const char *)data + length) ? nl + 1 : "";
			char header[256];
			char *args[8];
			int nargs = 0;
			char *p;

			//copy header line for safe tokenization
			{	size_t hlen = nl ? (size_t)(nl - line) : strlen(line);
				if (hlen >= sizeof(header)) hlen = sizeof(header)-1;
				memcpy(header, line, hlen);
				header[hlen] = 0;
			}

			//split header by spaces
			p = header;
			while (*p && nargs < 8)
			{
				while (*p == ' ') p++;
				if (!*p) break;
				args[nargs++] = p;
				while (*p && *p != ' ') p++;
				if (*p) *p++ = 0;
			}

			if (nargs >= 1)
			{
				//capture send context for the callback
				_ice_send_sock = acceptsock;
				_ice_send_addr = clientaddr;

				if (!strcmp(args[0], "ice_offer") && nargs >= 3)
					SVC_ICE_Offer(args[1], args[2], payload, dfunc.AddrToString(clientaddr, false), _Datagram_ICE_SendPacket);
				else if (!strcmp(args[0], "ice_ccand") && nargs >= 4)
					SVC_ICE_Candidate(args[1], args[2], args[3], payload, _Datagram_ICE_SendPacket);
			}
		}
		return;
	}
	if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
		return;
	if ((control & NETFLAG_LENGTH_MASK) != length)
		return;

	//sigh... FIXME: potentially abusive memcpy
	SZ_Clear(&net_message);
	SZ_Write(&net_message, data, length);

	MSG_BeginReading ();
	MSG_ReadLong();

	command = MSG_ReadByte();
	if (command == CCREQ_SERVER_INFO)
	{
		if (Q_strcmp(MSG_ReadString(), "QUAKE") != 0)
			return;

		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_SERVER_INFO);
		dfunc.GetSocketAddr(acceptsock, &newaddr);
		MSG_WriteString(&net_message, dfunc.AddrToString(&newaddr, false));
		MSG_WriteString(&net_message, hostname.string);
		MSG_WriteString(&net_message, sv.name);
		MSG_WriteByte(&net_message, net_activeconnections);
		MSG_WriteByte(&net_message, svs.maxclients);
		MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear(&net_message);
		return;
	}

	if (command == CCREQ_PLAYER_INFO)
	{
		int			playerNumber;
		int			activeNumber;
		int			clientNumber;
		client_t	*client;

		playerNumber = MSG_ReadByte();
		activeNumber = -1;

		for (clientNumber = 0, client = svs.clients; clientNumber < svs.maxclients; clientNumber++, client++)
		{
			if (client->active)
			{
				activeNumber++;
				if (activeNumber == playerNumber)
					break;
			}
		}

		if (clientNumber == svs.maxclients)
			return;

		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_PLAYER_INFO);
		MSG_WriteByte(&net_message, playerNumber);
		MSG_WriteString(&net_message, client->name);
		MSG_WriteLong(&net_message, client->colors);
		MSG_WriteLong(&net_message, (int)client->edict->v.frags);
		if (!client->netconnection)
		{
			MSG_WriteLong(&net_message, 0);
			MSG_WriteString(&net_message, "Bot");
		}
		else
		{
			MSG_WriteLong(&net_message, (int)(net_time - client->netconnection->connecttime));
			MSG_WriteString(&net_message, "private"); // woods (r00k)
		}
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear(&net_message);

		return;
	}

	if (command == CCREQ_RULE_INFO)
	{
		const char	*prevKey;
		char		info[2048], key[64], val[256];

		prevKey = MSG_ReadString();

		// build the full info string and iterate it — includes both
		// CVAR_SERVERINFO cvars and svs.serverinfo keys (set by QC mods)
		Datagram_GenerateGetInfoString(info, sizeof(info));

		// send the response
		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_RULE_INFO);
		if (Info_FindNextKey(info, prevKey, key, sizeof(key), val, sizeof(val)))
		{
			MSG_WriteString(&net_message, key);
			MSG_WriteString(&net_message, val);
		}
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear(&net_message);

		return;
	}

	if (command == CCREQ_RCON)
	{
		const char *password = MSG_ReadString();	//FIXME: this really needs crypto
		const char *response;

		rcon_response_address = *clientaddr;
		rcon_response_socket = acceptsock;
		rcon_response_landriver = net_landriverlevel;

		if (!*rcon_password.string)
			response = "rcon is not enabled on this server";
		else if (!strcmp(password, rcon_password.string))
		{
			qcvm_t *oldvm = qcvm;
			int saved_driverlevel = net_driverlevel;
			Con_Redirect(Datagram_Rcon_Flush);
			PR_SwitchQCVM(NULL);
			Cmd_ExecuteString(MSG_ReadString(), src_command);
			PR_SwitchQCVM(oldvm);
			Con_Redirect(NULL);
			net_landriverlevel = rcon_response_landriver;
			net_driverlevel = saved_driverlevel;	// commands (map, changelevel...) may poll every driver
			if (!sv.active)
				Host_EndGame("Server shut down from rcon.");	//stuff got cleaned up that parent functions care about... like the socket.
			return;
		}
		else if (!strcmp(password, "password"))
			response = "What, you really thought that would work? Seriously?";
		else if (!strcmp(password, "thebackdoor"))
			response = "Oh look! You found the backdoor. Don't let it slam you in the face on your way out.";
		else
			response = "Your password is just WRONG dude.";

		Datagram_Rcon_Flush(response);
		return;
	}

	if (command != CCREQ_CONNECT)
		return;

	if (Q_strcmp(MSG_ReadString(), "QUAKE") != 0)
		return;

	if (MSG_ReadByte() != NET_PROTOCOL_VERSION)
	{
		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_REJECT);
		MSG_WriteString(&net_message, "Incompatible version.\n");
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear(&net_message);
		return;
	}

	//read proquake extensions
	mod = MSG_ReadByte();
	if (msg_badread) mod = 0;
	/*mod_ver = */MSG_ReadByte();
	/*if (msg_badread) mod_ver = 0;
	mod_flags = */MSG_ReadByte();
	/*if (msg_badread) mod_flags = 0;*/
	mod_passwd = MSG_ReadLong();
	if (msg_badread) mod_passwd = 0;

	if (*password.string && strcmp(password.string, "none"))
	{	//FIXME: if this protocol is ever updated, this needs a nonce (eg based on client's IP+time, but requires round-trips to find that out, and confines of proquake's protocol makes it awkward)
		char *e;
		int pwd = strtol(password.string, &e, 0);
		if (*e)
			pwd = Com_BlockChecksum(password.string, strlen(password.string));
		if (mod_passwd != pwd)
		{
			//FIXME: add a short ban so they can't just keep trying
			//FIXME: CCREP_REJECT really needs to be a helper...
			SZ_Clear(&net_message);
			// save space for the header, filled in later
			MSG_WriteLong(&net_message, 0);
			MSG_WriteByte(&net_message, CCREP_REJECT);
			MSG_WriteString(&net_message, "bad/missing password.\n");
			*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
			dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
			SZ_Clear(&net_message);
			return;
		}
	}
	//else if (mod_passwd) thank you for telling me your password for some other server. I'm sure I'll put it to good use...

#ifdef BAN_TEST
	// check for a ban
	//fixme: no ipv6
	//fixme: only a single address? someone seriously underestimates tor.
	if (((struct sockaddr*)clientaddr)->sa_family == AF_INET)
	{
		in_addr_t	testAddr;
		testAddr = ((struct sockaddr_in *)clientaddr)->sin_addr.s_addr;
		if ((testAddr & banMask.s_addr) == banAddr.s_addr)
		{
			SZ_Clear(&net_message);
			// save space for the header, filled in later
			MSG_WriteLong(&net_message, 0);
			MSG_WriteByte(&net_message, CCREP_REJECT);
			MSG_WriteString(&net_message, "You have been banned.\n");
			*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
			dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
			SZ_Clear(&net_message);
			return;
		}
	}
#endif

	// see if this guy is already connected
	for (s = net_activeSockets; s; s = s->next)
	{
		if (s->driver != net_driverlevel)
			continue;
		if (s->disconnected)
			continue;
		ret = dfunc.AddrCompare(clientaddr, &s->addr);
		if (ret == 0)
		{
			int i;

			// is this a duplicate connection reqeust?
			if (ret == 0 && net_time - s->connecttime < 2.0)
			{
				// yes, so send a duplicate reply
				SZ_Clear(&net_message);
				// save space for the header, filled in later
				MSG_WriteLong(&net_message, 0);
				MSG_WriteByte(&net_message, CCREP_ACCEPT);
				dfunc.GetSocketAddr(s->socket, &newaddr);
				MSG_WriteLong(&net_message, dfunc.GetSocketPort(&newaddr));
				if (s->proquake_angle_hack)
				{
					MSG_WriteByte(&net_message, 1);	//proquake
					MSG_WriteByte(&net_message, 30);//ver 30 should be safe. 34 screws with our single-server-socket stuff.
					MSG_WriteByte(&net_message, PQF_IGNOREPORT);	//flags: 0x80==ignore port
				}
				*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
				dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
				SZ_Clear(&net_message);
				return;
			}
			// it's somebody coming back in from a crash/disconnect
			// so close the old qsocket and let their retry get them back in
//			NET_Close(s);
//			return;

			//FIXME: ideally we would just switch the connection over and restart it with a serverinfo packet.
			//warning: there might be packets in-flight which might mess up unreliable sequences.
			//so we attempt to ignore the request, and let the user restart.
			//FIXME: if this is an issue, it should be possible to reuse the previous connection's outgoing unreliable sequence. reliables should be less of an issue as stray ones will be ignored anyway.
			//FIXME: needs challenges, so that other clients can't determine ip's and spoof a reconnect.
			for (i = 0; i < svs.maxclients; i++)
			{
				if (svs.clients[i].netconnection == s)
				{
					NET_Close(s);	//close early, to avoid svc_disconnects confusing things.
					host_client = &svs.clients[i];
					SV_DropClient(false);
					break;
				}
			}
			return;
		}
	}

	//find a free player slot
	for (plnum=0 ; plnum<svs.maxclients ; plnum++)
		if (!svs.clients[plnum].active)
			break;
	if (plnum < svs.maxclients)
		sock = NET_NewQSocket ();
	else
		sock = NULL;	//can happen due to botclients.

	if (sock == NULL)
	{
		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_REJECT);
		MSG_WriteString(&net_message, "Server is full.\n");
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear(&net_message);
		return;
	}

	sock->proquake_angle_hack = (mod == 1);

	// everything is allocated, just fill in the details
	sock->isvirtual = true;
	sock->socket = acceptsock;
	sock->landriver = net_landriverlevel;
	sock->addr = *clientaddr;
	Q_strcpy(sock->trueaddress, dfunc.AddrToString(clientaddr, false));
	Q_strcpy(sock->maskedaddress, dfunc.AddrToString(clientaddr, true));

	// send him back the info about the server connection he has been allocated
	SZ_Clear(&net_message);
	// save space for the header, filled in later
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_ACCEPT);
	dfunc.GetSocketAddr(sock->socket, &newaddr);
	MSG_WriteLong(&net_message, dfunc.GetSocketPort(&newaddr));
//	MSG_WriteString(&net_message, dfunc.AddrToString(&newaddr));
	if (sock->proquake_angle_hack)
	{
		MSG_WriteByte(&net_message, 1);	//proquake
		MSG_WriteByte(&net_message, 30);//ver 30 should be safe. 34 screws with our single-server-socket stuff.
		MSG_WriteByte(&net_message, PQF_IGNOREPORT);
	}
	*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
	SZ_Clear(&net_message);

	//spawn the client.
	//FIXME: come up with some challenge mechanism so that we don't go to the expense of spamming serverinfos+modellists+etc until we know that its an actual connection attempt.
	svs.clients[plnum].netconnection = sock;
	SV_ConnectClient (plnum);
}

static int DNSLookupThread(void *vctx)
{
	struct heartbeatctx_s *ctx = vctx;
	size_t d, k;
	for (k = 0; k < ctx->nummasters; k++)
	{
		ctx->master[k].okay = false;
		for (d = 0; d < net_numlandrivers; d++)
		{
			if (net_landrivers[d].initialized && net_landrivers[d].listeningSock != INVALID_SOCKET)
			{
				if (net_landrivers[d].GetAddrFromName(ctx->master[k].name, &ctx->result[ctx->numresults].addr) >= 0)
				{
					ctx->result[ctx->numresults].ldrv = d;
					ctx->result[ctx->numresults].name = ctx->master[k].name;
					ctx->master[k].okay = true;
					ctx->numresults++;
				}
			}
		}
	}

	ctx->working = false;
	return true;
}

qsocket_t *Datagram_CheckNewConnections (void)
{
	struct heartbeatctx_s *ctx = heartbeatctx;
	//only needs to do master stuff now
	if (sv_public.value > 0)
	{
		if (ctx)
		{
			if (!ctx->working)
			{
				static char *str = "\377\377\377\377heartbeat DarkPlaces\n";
				size_t k, d;
				SDL_WaitThread(ctx->thread, NULL);

				if (sv_reportheartbeats.value)
					for (k = 0; k < ctx->nummasters; k++)
						if (!ctx->master[k].okay)
							Con_Warning("Unable to resolve master %s\n", ctx->master[k].name);
				for (k = 0; k < ctx->numresults; k++)
				{
					d = ctx->result[k].ldrv;
					if (sv_reportheartbeats.value)
						Con_Printf("Sending heartbeat to %s (%s)\n", ctx->result[k].name, net_landrivers[d].AddrToString(&ctx->result[k].addr, false));
					net_landrivers[d].Write(net_landrivers[d].listeningSock, (byte*)str, strlen(str), &ctx->result[k].addr);
				}

				Z_Free(ctx); //don't need it no more
				heartbeatctx = ctx = NULL;
			}
		}
		else if (islistening && Sys_DoubleTime() > heartbeat_time)
		{
			//darkplaces here refers to the master server protocol, rather than the game protocol
			//(specifies that the server responds to infoRequest packets from the master)
			size_t k, l = 0;
			heartbeat_time = Sys_DoubleTime() + q_max(30,sv_heartbeat_interval.value);

			for (k = 0; net_masters[k].string; k++)
				l += strlen(net_masters[k].string)+1;
			heartbeatctx = ctx = Z_Malloc(sizeof(*ctx) + l);
			for (k = 0, l = 0; net_masters[k].string; k++)
			{
				if (*net_masters[k].string)
				{
					strcpy(    (ctx->master[ctx->nummasters].name = (char*)(ctx+1)+l), net_masters[k].string);	//copy the names over, just in case there's races
					l += strlen(ctx->master[ctx->nummasters].name)+1;
					ctx->nummasters++;
				}
			}
			ctx->working = true;
			ctx->thread = SDL_CreateThread(DNSLookupThread, "heartbeatdns", ctx);
			if (!ctx->thread)	//bum...
				ctx->working = false;	//just clean it up later.
		}
	}

	return NULL;
}

static void _Datagram_SendServerQuery(struct qsockaddr *addr, qboolean master)
{
	SZ_Clear(&net_message);
	if (master) //assume false if you want only the protocol 15 servers.
	{
		MSG_WriteLong(&net_message, ~0);
		MSG_WriteString(&net_message, "getinfo");
	}
	else
	{
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREQ_SERVER_INFO);
		MSG_WriteString(&net_message, "QUAKE");
		MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	}
	dfunc.Write(dfunc.controlSock, net_message.data, net_message.cursize, addr);
	SZ_Clear(&net_message);
}

/*
============
_Datagram_SweepLoopback		// woods #localscan

Queries the preferred loopback family across a port range so that servers on
non-default ports can answer. IPv4 is preferred by landriver order, with IPv6
as the fallback. Returns false if this landriver cannot form a loopback address.
============
*/
static qboolean _Datagram_SweepLoopback (void)
{
	struct qsockaddr base, addr;
	char		str[64];
	int			count = NET_LOCALSCAN_PORTS;
	int			i, port;
	qboolean	sent = false;

	if (!dfunc.GetAddrFromName || !dfunc.SetSocketPort)
		return false;

	// resolve the loopback address once, then just re-port it: this landriver
	// may only speak one family
	q_snprintf(str, sizeof(str), "127.0.0.1:%d", DEFAULTnet_hostport);
	if (dfunc.GetAddrFromName(str, &base) != 0)
	{
		q_snprintf(str, sizeof(str), "[::1]:%d", DEFAULTnet_hostport);
		if (dfunc.GetAddrFromName(str, &base) != 0)
			return false;
	}

	for (i = 0; i < count; i++)
	{
		port = DEFAULTnet_hostport + i;
		if (port > 65535)
			break;
		addr = base;
		if (dfunc.SetSocketPort(&addr, port) != 0)
			continue;
		_Datagram_SendServerQuery(&addr, false);
		sent = true;
	}

	// a non-default net_hostport is worth probing even when it sits outside the sweep
	port = net_hostport;
	if (port > 0 && port <= 65535 &&
		(port < DEFAULTnet_hostport || port >= DEFAULTnet_hostport + count))
	{
		addr = base;
		if (dfunc.SetSocketPort(&addr, port) == 0)
		{
			_Datagram_SendServerQuery(&addr, false);
			sent = true;
		}
	}

	return sent;
}

static struct
{
	int driver;
	qboolean requery;
	qboolean master;
	struct qsockaddr addr;
} *hostlist;
size_t hostlist_count;
size_t hostlist_max;

static qboolean Datagram_IsSupportedNetQuakeProtocol(int protocol)
{
	return protocol == PROTOCOL_NETQUAKE ||
		protocol == PROTOCOL_FITZQUAKE ||
		protocol == PROTOCOL_RMQ ||
		protocol == PROTOCOL_VERSION_BJP3 ||
		protocol == PROTOCOL_VERSION_DP7;
}

static void _Datagram_AddPossibleHost(struct qsockaddr *addr, qboolean master)
{
	size_t u;
	for (u = 0; u < hostlist_count; u++)
	{
		if (!memcmp(&hostlist[u].addr, addr, sizeof(struct qsockaddr)) && hostlist[u].driver == net_landriverlevel)
		{	//we already know about it. it must have come from some other master. don't respam.
			return;
		}
	}
	if (hostlist_count == hostlist_max)
	{
		hostlist_max = hostlist_count + 16;
		hostlist = Z_Realloc(hostlist, sizeof(*hostlist)*hostlist_max);
	}
	hostlist[hostlist_count].addr = *addr;
	hostlist[hostlist_count].requery = true;
	hostlist[hostlist_count].master = master;
	hostlist[hostlist_count].driver = net_landriverlevel;
	hostlist_count++;
}

void Datagram_AddHostCacheInfo(struct qsockaddr *readaddr, const char *cname, const char *info)
{
	char tmp[1024], *e;
	char hostnamebuf[sizeof(hostcache[0].name)];
	char mapbuf[sizeof(hostcache[0].map)];
	char gamedirbuf[sizeof(hostcache[0].gamedir)];
	int p, connectprotocol;
	int users, maxusers;
	qboolean brokerentry = (readaddr == NULL);
	qboolean supported;
	enum
	{
		PT_NONE			= 0,
		PT_NETQUAKE		= 1<<0,	//accepts standard(+extended) netquake clients, presumably 666+ if its responding to queries like this.
		PT_DARKPLACES	= 1<<1,	//different handshakes, different protocol expectations.
		PT_QUAKEWORLD	= 1<<2,	//accepts standard(+extended) quakeworld clients.
		PT_REMASTER		= 1<<3,	//the rerelease engine ('QuakeEx' aka kex) has its own protocol
		PT_QUAKETV		= 1<<4,	//for watching qtv/mvd streams.
		PT_QWRELAY		= 1<<5,	//quakeworld-like, has a 'prx' userinfo key to say where to relay to.
	} t = 0;
	size_t n, i;

	if (!cname)
		cname = dfunc.AddrToString(readaddr, false);
	else
	{	//hack:
		//fte's brpwser port needed this at one point. now we just consider old versions of ftemaster to be buggy for any server where the broker won't be able to ask for details.
		//if the server is reported as having an *fp key then we expect the broker to be willing to punch a hole, allowing us to get some actual security out of it, as well as potentially getting past dodgy routers on the server in question.
		//FIXME: get eukara to update his ftemaster instance, so we have fewer buggy addresses...
		if (!strncmp(cname, "rtc:///udp/", 11))
			if (!*Info_GetKey(info, "*fp", tmp, sizeof(tmp)))
				cname += 11;
	}

	//match by cname instead of address...
	for (n = 0; n < hostCacheCount; n++)
	{
		if (!strcmp(hostcache[n].cname, cname))
			return;
	}

	// is it already there?
	if (n == hostCacheCount)
	{
		if (n == HOSTCACHESIZE)
			return; //can't add.
	}

	Info_GetKey(info, "hostname", hostnamebuf, sizeof(hostnamebuf));
	Info_GetKey(info, "mapname", mapbuf, sizeof(mapbuf));
	Info_GetKey(info, "modname", gamedirbuf, sizeof(gamedirbuf));

	Info_GetKey(info, "clients", tmp, sizeof(tmp));
	users = atoi(tmp);
	Info_GetKey(info, "sv_maxclients", tmp, sizeof(tmp));
	maxusers = atoi(tmp);
	Info_GetKey(info, "protocol", tmp, sizeof(tmp));
	p = strtol(tmp, &e, 10);
	if (*e)	while(*e)switch(*e++)
	{
	case 'n':	t|=PT_NETQUAKE; break;	//netquake, okay
	case 'd':	t|=PT_DARKPLACES; break;	//darkplaces, we can cope.
	case 'w':	t|=PT_QUAKEWORLD; break;	//quakeworld, no support
	case 'x':	t|=PT_REMASTER; break;	//remaster, requires dtls+twiddles.
	case 't':	t|=PT_QUAKETV; break;	//qtv, has basic qw->nq translation so we should be okay.
	case 'r':	t|=PT_QWRELAY; break;	//qwfwd-like, no support
	}
	else
		t = PT_DARKPLACES; //assume the worst for outdated servers.

	connectprotocol = p;
	if (t & PT_NETQUAKE)
	{
		Info_GetKey(info, "nqprotocol", tmp, sizeof(tmp));
		if (*tmp)
			connectprotocol = atoi(tmp);
	}

	/* "protocol" is the control protocol; "nqprotocol" is the game protocol. */
	supported = ((connectprotocol == NET_PROTOCOL_VERSION ||
		((t & PT_NETQUAKE) && Datagram_IsSupportedNetQuakeProtocol(connectprotocol))) &&
		(t & (PT_NETQUAKE | PT_DARKPLACES | PT_QUAKETV)));

	// Broker-fed entries should already contain a complete public listing.
	// Ignore malformed/unsupported summaries instead of filling the browser with junk rows.
	if (brokerentry && (!*mapbuf || maxusers <= 0 || !supported))
		return;

	// is it already there?
	if (n == hostCacheCount)
		hostCacheCount++;	//its new.

	q_strlcpy(hostcache[n].name, hostnamebuf, sizeof(hostcache[n].name));
	if (!*hostcache[n].name)
		q_strlcpy(hostcache[n].name, "UNNAMED", sizeof(hostcache[n].name));
	q_strlcpy(hostcache[n].map, mapbuf, sizeof(hostcache[n].map));
	q_strlcpy(hostcache[n].gamedir, gamedirbuf, sizeof(hostcache[n].gamedir));
	hostcache[n].users = users;
	hostcache[n].maxusers = maxusers;

	if (!supported)
	{	//server is unsupported. give it a star.
		q_strlcpy(hostcache[n].cname, hostcache[n].name, sizeof(hostcache[n].cname));
		q_snprintf(hostcache[n].name, sizeof(hostcache[n].name), "*%s", hostcache[n].cname);
	}
	if (readaddr)
	{
		hostcache[n].addr = *readaddr;
		hostcache[n].ldriver = net_landriverlevel;
	}
	else
	{
		Q_memset(&hostcache[n].addr, 0, sizeof(struct qsockaddr));
		hostcache[n].ldriver = -1;
	}
	hostcache[n].driver = net_driverlevel;
	q_strlcpy(hostcache[n].cname, cname, sizeof(hostcache[n].cname));

	// check for a name conflict
	for (i = 0; i < hostCacheCount; i++)
	{
		if (i == n)
			continue;
		if (q_strcasecmp (hostcache[n].cname, hostcache[i].cname) == 0)
		{	//this is a dupe.
			hostCacheCount--;
			break;
		}
		if (q_strcasecmp (hostcache[n].name, hostcache[i].name) == 0)
		{
			i = Q_strlen(hostcache[n].name);
			if (i < sizeof(hostcache[n].name)-1 && hostcache[n].name[i-1] > '8')
			{
				hostcache[n].name[i] = '0';
				hostcache[n].name[i+1] = 0;
			}
			else
				hostcache[n].name[i-1]++;

			i = -1;
		}
	}
}

void ResetHostlist (void) // woods #resethostlist
{
	memset(hostlist, 0, sizeof(hostlist[0]) * hostlist_max);
	hostlist_count = 0;
}

/*
============
_Datagram_IsOwnServerReply	// woods #localmpfix

The listen socket uses net_hostport while discovery uses an ephemeral control
port, so comparing the complete endpoints never recognized our own reply.
Ignore only our address on our active server port; separate local servers on
other ports remain discoverable.
============
*/
static qboolean _Datagram_IsOwnServerReply (struct qsockaddr *readaddr,
	struct qsockaddr *myaddr)
{
	struct qsockaddr readhost, myhost;

	if (!sv.active || !dfunc.GetSocketPort || !dfunc.SetSocketPort || !dfunc.AddrCompare)
		return false;
	if (dfunc.GetSocketPort(readaddr) != net_hostport)
		return false;

	readhost = *readaddr;
	myhost = *myaddr;
	if (dfunc.SetSocketPort(&readhost, 0) != 0 ||
		dfunc.SetSocketPort(&myhost, 0) != 0)
		return false;

	return dfunc.AddrCompare(&readhost, &myhost) == 0;
}

static qboolean _Datagram_SearchForHosts (qboolean xmit)
{
	int		ret;
	size_t	n;
	size_t	i;
	struct qsockaddr readaddr;
	struct qsockaddr myaddr;
	int		control;
	qboolean sentsomething = false;
	const char *cname;

	dfunc.GetSocketAddr (dfunc.controlSock, &myaddr);
	if (xmit)
	{
		if (slistScope != SLIST_LOCAL) // woods #localscan -- a loopback sweep must not drag in known internet hosts
		{
			for (i = 0; i < hostlist_count; i++)
				hostlist[i].requery = true;
		}

		SZ_Clear(&net_message);
		// save space for the header, filled in later
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREQ_SERVER_INFO);
		MSG_WriteString(&net_message, "QUAKE");
		MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));

		// woods #landedupe -- prefer IPv4 for LAN discovery. If IPv4 was
		// disabled or failed to initialize, the IPv6 landriver remains the fallback.
		if (slistScope != SLIST_INTERNET && slistScope != SLIST_LOCAL &&
			!(slistScope == SLIST_LAN && ipv4Available && myaddr.qsa_family == AF_INET6))
			dfunc.Broadcast(dfunc.controlSock, net_message.data, net_message.cursize);

		SZ_Clear(&net_message);

		if (slistScope == SLIST_INTERNET)
		{
			struct qsockaddr masteraddr;
			char *str;
			size_t m;
			for (m = 0; net_masters[m].string; m++)
			{
				if (!*net_masters[m].string)
					continue;
				if (dfunc.GetAddrFromName(net_masters[m].string, &masteraddr) >= 0)
				{
					const char *prot = com_protocolname.string;
					while (*prot)
					{	//send a request for each protocol
						prot = COM_Parse(prot);
						if (!prot)
							break;
						if (*com_token)
						{
							if (((struct sockaddr*)&masteraddr)->sa_family == AF_INET6)
								str = va("%c%c%c%cgetserversExt %s %u empty full ipv6"/*\x0A\n"*/, 255, 255, 255, 255, com_token, NET_PROTOCOL_VERSION);
							else
								str = va("%c%c%c%cgetservers %s %u empty full"/*\x0A\n"*/, 255, 255, 255, 255, com_token, NET_PROTOCOL_VERSION);
							dfunc.Write(dfunc.controlSock, (byte*)str, strlen(str), &masteraddr);
						}
					}
				}
			}
		}
		sentsomething = true;
	}

	while ((ret = dfunc.Read (dfunc.controlSock, net_message.data, net_message.maxsize, &readaddr)) > 0)
	{
		if (ret < (int) sizeof(int))
			continue;
		net_message.cursize = ret;

		// The loop driver already supplies the active listen server during a LAN search.
		if (_Datagram_IsOwnServerReply(&readaddr, &myaddr)) // woods #localmpfix
			continue;

		// is the cache full?
		if (hostCacheCount == HOSTCACHESIZE)
			continue;

		MSG_BeginReading ();
		control = BigLong(*((int *)net_message.data));
		MSG_ReadLong();
		if (control == -1)
		{
			if (msg_readcount+19 <= net_message.cursize && !strncmp((char*)net_message.data+msg_readcount, "getserversResponse", 18))
			{
				struct qsockaddr addr;
				int i;
				msg_readcount += 18;
				for(;;)
				{
					switch(MSG_ReadByte())
					{
					case '\\':
						memset(&addr, 0, sizeof(addr));
						((struct sockaddr_in*)&addr)->sin_family = AF_INET;
						for (i = 0; i < 4; i++)
							((byte*)&((struct sockaddr_in*)&addr)->sin_addr)[i] = MSG_ReadByte();
						((byte*)&((struct sockaddr_in*)&addr)->sin_port)[0] = MSG_ReadByte();
						((byte*)&((struct sockaddr_in*)&addr)->sin_port)[1] = MSG_ReadByte();
						if (!((struct sockaddr_in*)&addr)->sin_port)
							msg_badread = true;
						break;
					case '/':
						memset(&addr, 0, sizeof(addr));
						((struct sockaddr_in6*)&addr)->sin6_family = AF_INET6;
						for (i = 0; i < 16; i++)
							((byte*)&((struct sockaddr_in6*)&addr)->sin6_addr)[i] = MSG_ReadByte();
						((byte*)&((struct sockaddr_in6*)&addr)->sin6_port)[0] = MSG_ReadByte();
						((byte*)&((struct sockaddr_in6*)&addr)->sin6_port)[1] = MSG_ReadByte();
						if (!((struct sockaddr_in6*)&addr)->sin6_port)
							msg_badread = true;
						break;
					default:
						memset(&addr, 0, sizeof(addr));
						msg_badread = true;
						break;
					}
					if (msg_badread)
						break;
					_Datagram_AddPossibleHost(&addr, true);
					sentsomething = true;
				}
			}
			else if (msg_readcount+13 <= net_message.cursize && !strncmp((char*)net_message.data+msg_readcount, "infoResponse\n", 13))
			{	//response from a dpp7 server (or possibly 15, no idea really)
				const char *info = MSG_ReadString()+13;
				Datagram_AddHostCacheInfo(&readaddr, NULL, info);
			}
			continue;
		}
		if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
			continue;
		if ((control & NETFLAG_LENGTH_MASK) != ret)
			continue;

		if (MSG_ReadByte() != CCREP_SERVER_INFO)
			continue;

		MSG_ReadString();
		//dfunc.GetAddrFromName(MSG_ReadString(), &peeraddr);
		/*if (dfunc.AddrCompare(&readaddr, &peeraddr) != 0)
		{
			char read[NET_NAMELEN];
			char peer[NET_NAMELEN];
			q_strlcpy(read, dfunc.AddrToString(&readaddr), sizeof(read));
			q_strlcpy(peer, dfunc.AddrToString(&peeraddr), sizeof(peer));
			Con_SafePrintf("Server at %s claimed to be at %s\n", read, peer);
		}*/

		cname = dfunc.AddrToString(&readaddr, false);

		// search the cache for this server
		for (n = 0; n < hostCacheCount; n++)
		{
			if (!strcmp(hostcache[n].cname, cname))
				break;
		}

		// is it already there?
		if (n < hostCacheCount)
		{
			if (*hostcache[n].cname)
				continue;
		}
		else
		{
			// add it
			hostCacheCount++;
		}
		q_strlcpy(hostcache[n].name, MSG_ReadString(), sizeof(hostcache[n].name));
		if (!*hostcache[n].name)
			q_strlcpy(hostcache[n].name, "UNNAMED", sizeof(hostcache[n].name));
		q_strlcpy(hostcache[n].map, MSG_ReadString(), sizeof(hostcache[n].map));
		hostcache[n].users = MSG_ReadByte();
		hostcache[n].maxusers = MSG_ReadByte();
		if (MSG_ReadByte() != NET_PROTOCOL_VERSION)
		{
			q_strlcpy(hostcache[n].cname, hostcache[n].name, sizeof(hostcache[n].cname));
			hostcache[n].cname[14] = 0;
			q_snprintf(hostcache[n].name, sizeof(hostcache[n].name), "*%s", hostcache[n].cname);
		}
		Q_memcpy(&hostcache[n].addr, &readaddr, sizeof(struct qsockaddr));
		hostcache[n].driver = net_driverlevel;
		hostcache[n].ldriver = net_landriverlevel;
		q_strlcpy(hostcache[n].cname, cname, sizeof(hostcache[n].cname));

		// check for a name conflict
		for (i = 0; i < hostCacheCount; i++)
		{
			if (i == n)
				continue;
			if (q_strcasecmp (hostcache[n].cname, hostcache[i].cname) == 0)
			{	//this is a dupe.
				hostCacheCount--;
				break;
			}
			if (q_strcasecmp (hostcache[n].name, hostcache[i].name) == 0)
			{
				i = Q_strlen(hostcache[n].name);
				if (i < sizeof(hostcache[n].name)-1 && hostcache[n].name[i-1] > '8')
				{
					hostcache[n].name[i] = '0';
					hostcache[n].name[i+1] = 0;
				}
				else
					hostcache[n].name[i-1]++;

				i = -1;
			}
		}
	}

	if (!xmit && slistScope != SLIST_LOCAL) // woods #localscan -- keep stale requeries out of a loopback sweep
	{
		n = 4; //should be time-based. meh.
		for (i = 0; i < hostlist_count; i++)
		{
			if (hostlist[i].requery && hostlist[i].driver == net_landriverlevel)
			{
				hostlist[i].requery = false;
				_Datagram_SendServerQuery(&hostlist[i].addr, hostlist[i].master);
				sentsomething = true;
				n--;
				if (!n)
					break;
			}
		}
	}
	return sentsomething;
}

qboolean Datagram_SearchForHosts (qboolean xmit)
{
	qboolean ret = false;
	qboolean sweep = (xmit && slistScope == SLIST_LOCAL); // woods #localscan
	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (hostCacheCount == HOSTCACHESIZE)
			break;
		if (net_landrivers[net_landriverlevel].initialized)
		{
			if (sweep && _Datagram_SweepLoopback())
			{	// one loopback family is enough; a second would only duplicate hits
				sweep = false;
				ret = true;
			}
			ret |= _Datagram_SearchForHosts (xmit);
		}
	}
	return ret;
}

extern char	lastcattempt[NET_NAMELEN]; // woods verbose connection info

/* Each connect attempt lasts 2.5s before printing "still trying..." and
 * decrementing net_connectattempts, matching classic NetQuake. Retransmit
 * within each attempt on a stepped schedule (0.40 + 0.55 + 0.70 + 0.85 = 2.50s)
 * so healthy servers (<400ms RTT) see no extra packets, a dropped CCREP_ACCEPT
 * is retried well inside the 2.0s NetQuake server duplicate-connect window,
 * and VPN/GPN tunnels (such as WTFast) that drop initial packets while setting
 * up a route recover promptly instead of stalling 2.5-5.0s. */
#define DATAGRAM_CONNECT_ATTEMPT_TIMEOUT	2.5
#define DATAGRAM_CONNECT_RESEND_INITIAL		0.40
#define DATAGRAM_CONNECT_RESEND_STEP		0.15
#define DATAGRAM_CONNECT_RESEND_MAX			0.85
#define DATAGRAM_CONNECT_RESEND_TAIL_GUARD	0.15
#define DPGETCHALLENGE						"\xff\xff\xff\xffgetchallenge"

static void Datagram_SendConnectRequest (sys_socket_t newsock, struct qsockaddr *serveraddr,
	qboolean proquake_angle_hack, qboolean allowgetchallenge)
{
	SZ_Clear(&net_message);
	// save space for the header, filled in later
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_CONNECT);
	MSG_WriteString(&net_message, "QUAKE");
	MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
	if (proquake_angle_hack)
	{	/*Spike -- proquake compat. if both engines claim to be using mod==1 then 16bit client->server angles can be used. server->client angles remain 16bit*/
		char *e;
		int pwd;
		if (!*password.string || !strcmp(password.string, "none"))
			pwd = 0;	//no password specified, assume none.
		else
		{
			pwd = strtol(password.string, &e, 0);
			if (*e)	//something trailing = not a numer = hash it and send that.
				pwd = Com_BlockChecksum(password.string, strlen(password.string));
		}

		MSG_WriteByte(&net_message, 1); /*'mod', 1=proquake*/
		MSG_WriteByte(&net_message, 35); /*'mod' version*/  // woods for proquake version number on login, changed to 5 from 4
		MSG_WriteByte(&net_message, 0); /*flags*/
		MSG_WriteLong(&net_message, pwd); /*password*/

		//FTE adds a 'getchallenge' hint here for a challenge response instead of nq protocols. QW or DP would expect only a getchallenge.
		//by sending a getchallenge for fte servers, we can get the server to use dp-style handshakes, bypassing any serverside need for smurf pretection and thus the downsides of 'sv_listen_nq 1'
		if (allowgetchallenge)
		{
			if (!strchr(com_protocolname.string, '\"'))
				MSG_WriteString(&net_message, va("getchallenge %i \"%s\" qw=0 nq=1", 0, com_protocolname.string));
		}
	}
	*((int *)net_message.data) = BigLong(NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));

	if (allowgetchallenge)
	{
		//for dp compat. DP sends these in addition to the above packet.
		//if the (DP) server is running using vanilla protocols, it replies to the above, otherwise to the following, requiring both to be sent.
		//(challenges hinder a DOS issue known as smurfing, in that the client must prove that it owns the IP that it might be spoofing before any serious resources are used)
		//FTE servers will ignore the following ccreq if they received a challenge recently. this allows using the challenge's protocol info instead (but only if the server has sv_listen_dp set).
		//NOTE: QW clients include a \n here, DP does not. we don't support qw protocols, so we don't want to get mistaken for a qw client.
		dfunc.Write (newsock, (byte*)DPGETCHALLENGE, strlen(DPGETCHALLENGE), serveraddr);
	}

	//and the regular ccreq_connect.
	dfunc.Write (newsock, net_message.data, net_message.cursize, serveraddr);
	SZ_Clear(&net_message);
}

static void Datagram_SendDPConnectResponse (sys_socket_t newsock, struct qsockaddr *serveraddr, const char *challenge)
{
	char buf[1024];

	if (*password.string && !strchr(password.string, '\\') && !strchr(password.string, '\n'))
		challenge = va("%s\\password\\%s", challenge, password.string);	//needs a password. note: this is NOT encrypted! plus the cvar may still be set from a different server/config, leaking that to an untrusted one!
	if (*cl_name.string && !strchr(cl_name.string, '\\') && !strchr(cl_name.string, '\n'))
		challenge = va("%s\\name\\%s", challenge, cl_name.string);	//give a name, so we don't get called 'unconnected'
	q_snprintf(buf, sizeof(buf), "%c%c%c%cconnect\\protocol\\darkplaces 3\\protocols\\RMQ FITZ DP7 NEHAHRABJP3 QUAKE\\challenge\\%s", 255, 255, 255, 255, challenge);
	dfunc.Write (newsock, (byte*)buf, strlen(buf), serveraddr);
}

static void Datagram_SaveRejectReason (char *dst, size_t dstsize, const char *text)
{
	size_t len;

	if (!dst || !dstsize)
		return;
	if (!text)
		text = "";
	q_strlcpy(dst, text, dstsize);
	len = strlen(dst);
	while (len > 0 && (dst[len - 1] == '\n' || dst[len - 1] == '\r'))
		dst[--len] = '\0';
	if (!*dst)
		q_strlcpy(dst, "Rejected", dstsize);
}

static qsocket_t *_Datagram_Connect (struct qsockaddr *serveraddr)
{
	struct qsockaddr readaddr;
	qsocket_t	*sock;
	sys_socket_t		newsock;
	int			ret;
	int			reps;
	double		start_time;
	double		now;
	double		resend_interval;
	double		next_resend_time;
	int			control;
	const char		*reason;
	char		reject_reason[64] = {0};
	int port;
	int probe_port_override;
	qboolean allowgetchallenge = true;
	qboolean saw_qw_challenge = false;

	newsock = NET_PortPingProbe_TakePendingSocket(net_landriverlevel, &probe_port_override);
	if (newsock != INVALID_SOCKET)
		Con_DPrintf("Port ping probe: reusing confirmed source port %d socket\n", probe_port_override);

	if (newsock == INVALID_SOCKET && probe_port_override > 0)
	{
		newsock = dfunc.Open_Socket(probe_port_override);
		if (newsock == INVALID_SOCKET)
			Con_DPrintf("Port ping probe: source port %d unavailable, falling back to OS-assigned source port\n", probe_port_override);
	}

	if (newsock == INVALID_SOCKET)
		newsock = dfunc.Open_Socket(0);

	if (newsock == INVALID_SOCKET)
		return NULL;

	sock = NET_NewQSocket ();
	if (sock == NULL)
		goto ErrorReturn2;
	sock->socket = newsock;
	sock->landriver = net_landriverlevel;
	q_strlcpy(sock->resolvedaddress, dfunc.AddrToString(serveraddr, false),
		sizeof(sock->resolvedaddress));

	// connect to the host
	if (dfunc.Connect (newsock, serveraddr) == -1)
		goto ErrorReturn;

	sock->proquake_angle_hack = true;
	Con_DWarning("Attempting to use ProQuake angle hack\n");

	// send the connection request
	SCR_UpdateScreen ();

	const int totalAttempts = q_max(1, (int)net_connectattempts.value); // woods, minimum 1 attempt #connectretry

	for (reps = 0; reps < totalAttempts; reps++) // woods
	{
		Datagram_SendConnectRequest (newsock, serveraddr, sock->proquake_angle_hack, allowgetchallenge);
		start_time = SetNetTime();
		now = start_time;
		resend_interval = DATAGRAM_CONNECT_RESEND_INITIAL;
		next_resend_time = start_time + resend_interval;

		do
		{
			ret = dfunc.Read (newsock, net_message.data, net_message.maxsize, &readaddr);
			// if we got something, validate it
			if (ret > 0)
			{
				// is it from the right place?
				if (dfunc.AddrCompare(&readaddr, serveraddr) != 0)
				{
					Con_SafePrintf("wrong reply address\n");
					Con_SafePrintf("Expected: %s | %s\n", dfunc.AddrToString (serveraddr, false), StrAddr(serveraddr));
					Con_SafePrintf("Received: %s | %s\n", dfunc.AddrToString (&readaddr, false), StrAddr(&readaddr));
					SCR_UpdateScreen ();
					ret = 0;
					continue;
				}

				if (ret < (int) sizeof(int))
				{
					ret = 0;
					continue;
				}

				net_message.cursize = ret;
				MSG_BeginReading ();

				control = BigLong(*((int *)net_message.data));
				MSG_ReadLong();
				if (control == -1)
				{
					char *e;
					const char *s = MSG_ReadString();
					if (!strncmp(s, "challenge ", 10))
					{	//either a q2 or dp server...
						Datagram_SendDPConnectResponse (newsock, serveraddr, s + 10);
						next_resend_time = q_max(next_resend_time, SetNetTime() + DATAGRAM_CONNECT_RESEND_INITIAL);
						ret = 0;
						continue;
					}
					else if (!strncmp(s, "c", 1) && strtol(s+1, &e, 0) && !*e)
					{	//qw server... but we were trying to look like dp cos we don't do qw...
						//stop trying to look like dp so we don't confuse servers that prefer to send qw challenges inseead of nq ones.
						allowgetchallenge = false;
						saw_qw_challenge = true;
						ret = 0;
						continue;
					}
					else if (!strcmp(s, "accept"))
					{
						Q_memcpy(&sock->addr, serveraddr, sizeof(struct qsockaddr));
						sock->proquake_angle_hack = false;
						port = 0;	//don't force it.
						goto dpserveraccepted;
					}
					else if (!strncmp(s, "reject ", 7))
					{	//single line message, mostly. keep listening for an NQ accept, but report this reason if none arrives.
						allowgetchallenge = false;
						Datagram_SaveRejectReason(reject_reason, sizeof(reject_reason), s + 7);
						ret = 0;
						continue;
					}
					else if (!strncmp(s, "print\n", 6))
					{	//qw rejections. just in case.
						ret = 0;
						continue;
						/*
						reason = s+6;
						Con_Printf("%s\n", reason);
						q_strlcpy(m_return_reason, reason, sizeof(m_return_reason));
						goto ErrorReturn;*/
					}

					ret = 0;
					continue;
				}
				if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
				{
					ret = 0;
					continue;
				}
				if ((control & NETFLAG_LENGTH_MASK) != ret)
				{
					ret = 0;
					continue;
				}
				if (net_message.cursize >= 5 && net_message.data[4] == CCREP_SERVER_INFO)
				{
					ret = 0;
					continue;
				}
			}

			now = SetNetTime();
			if (ret == 0 && now >= next_resend_time &&
				(now - start_time) < (DATAGRAM_CONNECT_ATTEMPT_TIMEOUT - DATAGRAM_CONNECT_RESEND_TAIL_GUARD))
			{
				Con_DPrintf("connect: resending handshake (attempt %d/%d, +%.0fms)\n",
					reps + 1, totalAttempts, (now - start_time) * 1000.0);
				Datagram_SendConnectRequest (newsock, serveraddr, sock->proquake_angle_hack, allowgetchallenge);
				resend_interval = q_min(resend_interval + DATAGRAM_CONNECT_RESEND_STEP, DATAGRAM_CONNECT_RESEND_MAX);
				next_resend_time = now + resend_interval;
			}
		}
		while (ret == 0 && (SetNetTime() - start_time) < DATAGRAM_CONNECT_ATTEMPT_TIMEOUT);

		if (ret)
			break;

		int attemptsLeft = totalAttempts - reps - 1;
		if (attemptsLeft > 0)
		{
			Con_SafePrintf("still trying... (%d attempt%s left)\n",attemptsLeft, attemptsLeft == 1 ? "" : "s");
			SCR_UpdateScreen ();
		}
	}

	if (ret == 0)
	{
		if (*reject_reason)
			reason = reject_reason;
		else if (saw_qw_challenge)
			reason = "QuakeWorld server";
		else
			reason = "No Response";
		Con_Printf("%s\n", reason);
		q_strlcpy(m_return_reason, reason, sizeof(m_return_reason));
		goto ErrorReturn;
	}

	if (ret == -1)
	{
		reason = "Network Error";
		Con_Printf("%s\n", reason);
		Q_strcpy(m_return_reason, reason);
		goto ErrorReturn;
	}

	ret = MSG_ReadByte();
	if (ret == CCREP_REJECT)
	{
		reason = MSG_ReadString();
		Con_Printf("%s\n", reason);
		q_strlcpy(m_return_reason, reason, sizeof(m_return_reason));
		goto ErrorReturn;
	}

	if (ret == CCREP_ACCEPT)
	{
		Q_memcpy(&sock->addr, serveraddr, sizeof(struct qsockaddr));
		port = MSG_ReadLong();
		if (msg_badread)
			port = 0;	//QE omits the port number, for good reason. not that we're likely to see it, but oh well.
	}
	else
	{
		reason = "Bad Response";
		Con_Printf("%s\n", reason);
		Q_strcpy(m_return_reason, reason);
		goto ErrorReturn;
	}

	if (sock->proquake_angle_hack)
	{
		byte mod = (msg_readcount<net_message.cursize)?MSG_ReadByte():0;
		byte ver = (msg_readcount<net_message.cursize)?MSG_ReadByte():0;
		byte flags = (msg_readcount<net_message.cursize)?MSG_ReadByte():0;
		(void)ver;

		if (mod == MOD_PROQUAKE)
		{
			if (flags & PQF_CHEATFREE)
			{
				reason = "Server is incompatible";
				Con_Printf("%s\n", reason);
				Q_strcpy(m_return_reason, reason);
				goto ErrorReturn;
			}
			if (flags & PQF_IGNOREPORT)
				port = 0; //don't switch it, for non-identity port forwarding.
			sock->proquake_angle_hack = true;
		}
		else
			sock->proquake_angle_hack = false;
	}

dpserveraccepted:
	if (port)	//spike --- don't change the remote port if the server doesn't want us to. this allows servers to use port forwarding with less issues, assuming the server uses the same port for all clients.
		dfunc.SetSocketPort (&sock->addr, port);

	dfunc.GetNameFromAddr (serveraddr, sock->trueaddress);
	q_strlcpy (sock->maskedaddress, sock->trueaddress, sizeof(sock->maskedaddress));

	Con_Printf ("Connection accepted\n");
	sock->lastMessageTime = SetNetTime();

	// switch the connection to the specified address
	if (dfunc.Connect (newsock, &sock->addr) == -1)
	{
		reason = "Connect to Game failed";
		Con_Printf("%s\n", reason);
		Q_strcpy(m_return_reason, reason);
		goto ErrorReturn;
	}

	/*Spike's rant about NATs:
	We sent a packet to the server's control port.
	The server replied from that control port. all is well so far.
	The server is now about(or already did, yay resends) to send us a packet from its data port to our address.
	The nat will (correctly) see a packet from a different remote address:port.
	The local nat has two options here. 1) assume that the wrong port is fine. 2) drop it. Dropping it is far more likely.
	The NQ code will not send any unreliables until we have received the serverinfo. There are no reliables that need to be sent either.
	Normally we won't send ANYTHING until we get that packet.
	Which will never happen because the NAT will never let it through.
	So, if we want to get away without fixing everyone else's server (which is also quite messy),
		the easy way around this dilema is to just send some (small) useless packet to what we believe to be the server's data port.
	A single unreliable clc_nop should do it. There's unlikely to be much packetloss on our local lan (so long as our host buffers outgoing packets on a per-socket basis or something),
		so we don't normally need to resend. We don't really care if the server can even read it properly, but its best to avoid warning prints.
	With that small outgoing packet, our local nat will think we initiated the request.
	HOPEFULLY it'll reuse the same public port+address. Most home routers will, but not all, most hole-punching techniques depend upon such behaviour.
	Note that proquake 3.4+ will actually wait for a packet from the new client, which solves that (but makes the nop mandatory, so needs to be reliable).

	the nop is actually sent inside CL_EstablishConnection where it has cleaner access to the client's pending reliable message.

	Note that we do fix our own server. This means that we can easily run on a home nat. the heartbeats to the master will open up a public port with most routers.
	And if that doesn't work, then its easy enough to port-forward a single known port instead of having to DMZ the entire network.
	I don't really expect that many people will use this, but it'll be nice for the occasional coop game.
	(note that this makes the nop redundant, but that's a different can of worms)
	*/

	m_return_onerror = false;
	return sock;

ErrorReturn:
	NET_FreeQSocket(sock);
ErrorReturn2:
	dfunc.Close_Socket(newsock);
	if (m_return_onerror)
	{
		key_dest = key_menu;
		m_state = m_return_state;
		m_return_onerror = false;

		IN_UpdateGrabs();
	}
	return NULL;
}

typedef enum
{
	DATAGRAM_CONNECT_PHASE_IDLE = 0,
	DATAGRAM_CONNECT_PHASE_RESOLVE,
	DATAGRAM_CONNECT_PHASE_RESOLVE_WAIT,
	DATAGRAM_CONNECT_PHASE_OPEN_SOCKET,
	DATAGRAM_CONNECT_PHASE_SEND_REQUEST,
	DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE
} datagram_connect_phase_t;

/* OS resolver calls are not portably cancelable. A canceled connection drops
 * ownership immediately while the lookup finishes in the background; the
 * main thread reaps it later, and this cap prevents reconnect spam from
 * creating an unbounded number of resolver threads. */
#define DATAGRAM_CONNECT_MAX_ABANDONED_RESOLVERS 4

typedef struct datagram_connect_resolver_s
{
	SDL_Thread *thread;
	SDL_AtomicInt done;
	SDL_AtomicInt canceled;
	char address[MAX_SERVER_ADDRESS_LEN + 16];
	qboolean enabled[MAX_NET_DRIVERS];
	qboolean resolved[MAX_NET_DRIVERS];
	struct qsockaddr addresses[MAX_NET_DRIVERS];
	struct datagram_connect_resolver_s *next;
} datagram_connect_resolver_t;

typedef struct
{
	qboolean active;
	datagram_connect_phase_t phase;
	char resolve_address[MAX_SERVER_ADDRESS_LEN + 16];
	qboolean resolve_async;
	qboolean resolve_attempted[MAX_NET_DRIVERS];
	qboolean resolved[MAX_NET_DRIVERS];
	struct qsockaddr resolved_addresses[MAX_NET_DRIVERS];
	datagram_connect_resolver_t *resolver;
	int landriver;
	struct qsockaddr serveraddr;
	sys_socket_t newsock;
	qsocket_t *sock;
	int total_attempts;
	int attempt;
	double attempt_start_time;
	double next_resend_time;
	double resend_interval;
	qboolean allowgetchallenge;
	qboolean saw_qw_challenge;
	char reject_reason[64];
	char reason[64];
	qboolean probe_target_attempted;
	qboolean probe_fallback_started;
} datagram_connect_ctx_t;

static datagram_connect_ctx_t datagram_connect_ctx;
static datagram_connect_resolver_t *datagram_connect_abandoned_resolvers;
static int datagram_connect_abandoned_resolver_count;

static int Datagram_ConnectResolverWorker(void *data)
{
	datagram_connect_resolver_t *resolver = (datagram_connect_resolver_t *)data;
	int i;

	for (i = 0; i < net_numlandrivers; i++)
	{
		if (SDL_GetAtomicInt(&resolver->canceled))
			break;
		if (!resolver->enabled[i])
			continue;
		if (net_landrivers[i].GetAddrFromName(resolver->address,
			&resolver->addresses[i]) != -1)
			resolver->resolved[i] = true;
	}

	SDL_SetAtomicInt(&resolver->done, 1);
	return 0;
}

static void Datagram_ConnectResolverFree(datagram_connect_resolver_t *resolver)
{
	if (!resolver)
		return;
	if (resolver->thread)
		SDL_WaitThread(resolver->thread, NULL);
	free(resolver);
}

static void Datagram_ConnectResolverReapAbandoned(qboolean wait_all)
{
	datagram_connect_resolver_t **link = &datagram_connect_abandoned_resolvers;

	while (*link)
	{
		datagram_connect_resolver_t *resolver = *link;

		if (!wait_all && !SDL_GetAtomicInt(&resolver->done))
		{
			link = &resolver->next;
			continue;
		}

		*link = resolver->next;
		datagram_connect_abandoned_resolver_count--;
		Datagram_ConnectResolverFree(resolver);
	}
}

static void Datagram_ConnectResolverAbandon(void)
{
	datagram_connect_resolver_t *resolver = datagram_connect_ctx.resolver;

	if (!resolver)
		return;
	datagram_connect_ctx.resolver = NULL;
	SDL_SetAtomicInt(&resolver->canceled, 1);
	resolver->next = datagram_connect_abandoned_resolvers;
	datagram_connect_abandoned_resolvers = resolver;
	datagram_connect_abandoned_resolver_count++;
}

static datagram_connect_resolver_t *Datagram_ConnectResolverStart(const char *address,
	int landriver)
{
	datagram_connect_resolver_t *resolver;

	Datagram_ConnectResolverReapAbandoned(false);
	if (datagram_connect_abandoned_resolver_count >=
		DATAGRAM_CONNECT_MAX_ABANDONED_RESOLVERS)
	{
		Con_DWarning("Connect resolver: too many canceled lookups are still running\n");
		return NULL;
	}

	resolver = (datagram_connect_resolver_t *)calloc(1, sizeof(*resolver));
	if (!resolver)
		return NULL;
	q_strlcpy(resolver->address, address, sizeof(resolver->address));
	if (landriver < 0 || landriver >= net_numlandrivers ||
		!net_landrivers[landriver].initialized ||
		!net_landrivers[landriver].GetAddrFromName)
	{
		free(resolver);
		return NULL;
	}
	resolver->enabled[landriver] = true;
	SDL_SetAtomicInt(&resolver->done, 0);
	SDL_SetAtomicInt(&resolver->canceled, 0);
	resolver->thread = SDL_CreateThread(Datagram_ConnectResolverWorker,
		"connectdns", resolver);
	if (!resolver->thread)
	{
		Con_DWarning("Connect resolver: unable to create worker thread: %s\n",
			SDL_GetError());
		free(resolver);
		return NULL;
	}

	return resolver;
}

static void Datagram_ConnectResolverConsume(void)
{
	datagram_connect_resolver_t *resolver = datagram_connect_ctx.resolver;
	int i;

	if (!resolver)
		return;
	if (resolver->thread)
	{
		SDL_WaitThread(resolver->thread, NULL);
		resolver->thread = NULL;
	}
	for (i = 0; i < net_numlandrivers; i++)
	{
		if (!resolver->enabled[i])
			continue;
		datagram_connect_ctx.resolve_attempted[i] = true;
		datagram_connect_ctx.resolved[i] = resolver->resolved[i];
		if (resolver->resolved[i])
			datagram_connect_ctx.resolved_addresses[i] = resolver->addresses[i];
	}
	datagram_connect_ctx.resolver = NULL;
	free(resolver);
}

static void Datagram_ConnectResolverShutdown(void)
{
	Datagram_ConnectResolverAbandon();
	Datagram_ConnectResolverReapAbandoned(true);
}

static void Datagram_ConnectAsyncSetReason(const char *reason)
{
	if (!reason || !*reason)
		reason = "connect failed";
	q_strlcpy(datagram_connect_ctx.reason, reason, sizeof(datagram_connect_ctx.reason));
}

static void Datagram_ConnectAsyncReleaseSocket(void)
{
	if (datagram_connect_ctx.sock)
	{
		NET_FreeQSocket(datagram_connect_ctx.sock);
		datagram_connect_ctx.sock = NULL;
	}

	if (datagram_connect_ctx.newsock != INVALID_SOCKET)
	{
		if (datagram_connect_ctx.landriver >= 0 &&
			datagram_connect_ctx.landriver < net_numlandrivers &&
			net_landrivers[datagram_connect_ctx.landriver].Close_Socket)
		{
			net_landrivers[datagram_connect_ctx.landriver].Close_Socket(datagram_connect_ctx.newsock);
		}
		datagram_connect_ctx.newsock = INVALID_SOCKET;
	}
}

static void Datagram_ConnectAsyncFinalizeFailure(void)
{
	NET_PortPingProbe_ClearPendingSocket();

	if (*datagram_connect_ctx.reason)
		q_strlcpy(m_return_reason, datagram_connect_ctx.reason, sizeof(m_return_reason));
	else
		m_return_reason[0] = 0;

	if (m_return_onerror)
	{
		key_dest = key_menu;
		m_state = m_return_state;
		m_return_onerror = false;
		IN_UpdateGrabs();
	}
}

static void Datagram_ConnectAsyncStepToNextDriver(void)
{
	Datagram_ConnectAsyncReleaseSocket();
	if (datagram_connect_ctx.probe_target_attempted &&
		!datagram_connect_ctx.probe_fallback_started)
	{
		/* The measured endpoint gets first choice, but a failed handshake must
		 * not suppress the ordinary IPv4/IPv6 fallback sequence. */
		datagram_connect_ctx.landriver = 0;
		datagram_connect_ctx.probe_fallback_started = true;
	}
	else
	{
		datagram_connect_ctx.landriver++;
	}
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE;
	datagram_connect_ctx.attempt = 0;
	datagram_connect_ctx.attempt_start_time = 0;
	datagram_connect_ctx.next_resend_time = 0;
	datagram_connect_ctx.resend_interval = 0;
	datagram_connect_ctx.allowgetchallenge = true;
	datagram_connect_ctx.saw_qw_challenge = false;
	datagram_connect_ctx.reject_reason[0] = '\0';
}

static void Datagram_ConnectAsyncSendRequest(qboolean reset_attempt_timer)
{
	double now;

	net_landriverlevel = datagram_connect_ctx.landriver;
	Datagram_SendConnectRequest(datagram_connect_ctx.newsock,
		&datagram_connect_ctx.serveraddr,
		datagram_connect_ctx.sock->proquake_angle_hack,
		datagram_connect_ctx.allowgetchallenge);
	now = SetNetTime();
	if (reset_attempt_timer)
	{
		datagram_connect_ctx.attempt_start_time = now;
		datagram_connect_ctx.resend_interval = DATAGRAM_CONNECT_RESEND_INITIAL;
	}
	else
	{
		datagram_connect_ctx.resend_interval = q_min(
			datagram_connect_ctx.resend_interval + DATAGRAM_CONNECT_RESEND_STEP,
			DATAGRAM_CONNECT_RESEND_MAX);
	}
	datagram_connect_ctx.next_resend_time = now + datagram_connect_ctx.resend_interval;
}

qboolean NET_DatagramConnectPending(void)
{
	return datagram_connect_ctx.active;
}

void NET_DatagramConnectMaintenance(void)
{
	Datagram_ConnectResolverReapAbandoned(false);
}

void NET_DatagramConnectCancel(void)
{
	NET_DatagramConnectMaintenance();
	if (!datagram_connect_ctx.active)
		return;

	Datagram_ConnectAsyncReleaseSocket();
	Datagram_ConnectResolverAbandon();
	datagram_connect_ctx.active = false;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
	datagram_connect_ctx.landriver = -1;
}

qboolean NET_DatagramConnectStart(const char *host)
{
	char normalized_host[NET_NAMELEN];
	char resolve_address[MAX_SERVER_ADDRESS_LEN + 16];
	net_endpoint_t endpoint;
	qboolean resolve_async = true;
	qboolean probe_resolution_failed;
	int i;

	NET_DatagramConnectCancel();

	if (!host || !*host)
		return false;

	probe_resolution_failed = NET_PortPingProbe_TakeResolutionFailure(host);
	host = Strip_Port(host);
	q_strlcpy(normalized_host, host, sizeof(normalized_host));
	if (NET_ParseEndpoint(normalized_host, net_hostport, &endpoint))
	{
		/* IPv6 conversion still goes through getaddrinfo on some platforms, so
		 * only IPv4 literals use the synchronous numeric fast path. */
		resolve_async = endpoint.kind != NET_HOST_IPV4;
		endpoint.port = net_hostport;
		endpoint.port_explicit = true;
		if (!NET_FormatEndpoint(&endpoint, true, resolve_address,
			sizeof(resolve_address)))
			return false;
	}
	else
	{
		q_strlcpy(resolve_address, normalized_host, sizeof(resolve_address));
	}
	memset(&datagram_connect_ctx, 0, sizeof(datagram_connect_ctx));
	datagram_connect_ctx.active = true;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE;
	datagram_connect_ctx.resolve_async = resolve_async;
	datagram_connect_ctx.landriver = 0;
	datagram_connect_ctx.newsock = INVALID_SOCKET;
	datagram_connect_ctx.total_attempts = q_max(1, (int)net_connectattempts.value);
	q_strlcpy(datagram_connect_ctx.resolve_address, resolve_address,
		sizeof(datagram_connect_ctx.resolve_address));
	if (resolve_async && probe_resolution_failed)
	{
		/* The immediately preceding probe already failed resolution for every
		 * enabled family; do not repeat the same blocking OS queries. */
		for (i = 0; i < net_numlandrivers; i++)
			datagram_connect_ctx.resolve_attempted[i] = true;
	}

	return true;
}

net_connect_result_t NET_DatagramConnectFrame(qsocket_t **outsock, const char **outreason)
{
	struct qsockaddr readaddr;
	int ret;
	int control;
	int port;
	const char *reason = NULL;
	qboolean try_next_driver = false;

	if (outsock)
		*outsock = NULL;
	if (outreason)
		*outreason = NULL;

	if (!datagram_connect_ctx.active)
		return NET_CONNECT_FAILED;

	Datagram_ConnectResolverReapAbandoned(false);
	SetNetTime();

	while (datagram_connect_ctx.active)
	{
		switch (datagram_connect_ctx.phase)
		{
		case DATAGRAM_CONNECT_PHASE_RESOLVE:
			if (NET_PortPingProbe_GetPendingTarget(&datagram_connect_ctx.landriver,
				&datagram_connect_ctx.serveraddr) &&
				net_landrivers[datagram_connect_ctx.landriver].initialized)
			{
				datagram_connect_ctx.probe_target_attempted = true;
				Con_DPrintf("Port ping probe: connecting to selected endpoint %s via %s\n",
					net_landrivers[datagram_connect_ctx.landriver].AddrToString(
						&datagram_connect_ctx.serveraddr, false),
					net_landrivers[datagram_connect_ctx.landriver].name);
				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_OPEN_SOCKET;
				break;
			}

			for (; datagram_connect_ctx.landriver < net_numlandrivers; datagram_connect_ctx.landriver++)
			{
				if (!net_landrivers[datagram_connect_ctx.landriver].initialized)
					continue;

				if (datagram_connect_ctx.resolve_async)
				{
					if (!net_landrivers[datagram_connect_ctx.landriver].GetAddrFromName)
						continue;
					if (!datagram_connect_ctx.resolve_attempted[datagram_connect_ctx.landriver])
					{
						/* A canceled OS lookup cannot be interrupted. Queue this
						 * connection until a bounded resolver slot becomes free. */
						Datagram_ConnectResolverReapAbandoned(false);
						if (datagram_connect_abandoned_resolver_count >=
							DATAGRAM_CONNECT_MAX_ABANDONED_RESOLVERS)
							return NET_CONNECT_PENDING;

						datagram_connect_ctx.resolver = Datagram_ConnectResolverStart(
							datagram_connect_ctx.resolve_address,
							datagram_connect_ctx.landriver);
						if (!datagram_connect_ctx.resolver)
						{
							Datagram_ConnectAsyncSetReason("Resolver unavailable");
							Datagram_ConnectAsyncFinalizeFailure();
							datagram_connect_ctx.active = false;
							datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
							if (outreason)
								*outreason = datagram_connect_ctx.reason;
							return NET_CONNECT_FAILED;
						}
						datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE_WAIT;
						return NET_CONNECT_PENDING;
					}
					if (!datagram_connect_ctx.resolved[datagram_connect_ctx.landriver])
						continue;
					datagram_connect_ctx.serveraddr =
						datagram_connect_ctx.resolved_addresses[datagram_connect_ctx.landriver];
				}
				else
				{
					net_landriverlevel = datagram_connect_ctx.landriver;
					if (!dfunc.GetAddrFromName ||
						dfunc.GetAddrFromName(datagram_connect_ctx.resolve_address,
							&datagram_connect_ctx.serveraddr) != 0)
						continue;
				}

				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_OPEN_SOCKET;
				break;
			}

			if (datagram_connect_ctx.phase != DATAGRAM_CONNECT_PHASE_OPEN_SOCKET)
			{
				if (!*datagram_connect_ctx.reason)
					Datagram_ConnectAsyncSetReason("Could not resolve");
				Datagram_ConnectAsyncFinalizeFailure();
				datagram_connect_ctx.active = false;
				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
				if (outreason)
					*outreason = datagram_connect_ctx.reason;
				return NET_CONNECT_FAILED;
			}
			break;

		case DATAGRAM_CONNECT_PHASE_RESOLVE_WAIT:
			if (!datagram_connect_ctx.resolver)
			{
				Datagram_ConnectAsyncSetReason("Resolver unavailable");
				Datagram_ConnectAsyncFinalizeFailure();
				datagram_connect_ctx.active = false;
				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
				if (outreason)
					*outreason = datagram_connect_ctx.reason;
				return NET_CONNECT_FAILED;
			}
			if (!SDL_GetAtomicInt(&datagram_connect_ctx.resolver->done))
				return NET_CONNECT_PENDING;
			Datagram_ConnectResolverConsume();
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE;
			break;

		case DATAGRAM_CONNECT_PHASE_OPEN_SOCKET:
		{
			int probe_port_override;

			net_landriverlevel = datagram_connect_ctx.landriver;
			datagram_connect_ctx.newsock = NET_PortPingProbe_TakePendingSocket(
				datagram_connect_ctx.landriver, &probe_port_override);
			if (datagram_connect_ctx.newsock != INVALID_SOCKET)
				Con_DPrintf("Port ping probe: reusing confirmed source port %d socket\n", probe_port_override);

			if (datagram_connect_ctx.newsock == INVALID_SOCKET && probe_port_override > 0)
			{
				datagram_connect_ctx.newsock = dfunc.Open_Socket(probe_port_override);
				if (datagram_connect_ctx.newsock == INVALID_SOCKET)
					Con_DPrintf("Port ping probe: source port %d unavailable, falling back to OS-assigned source port\n", probe_port_override);
			}

			if (datagram_connect_ctx.newsock == INVALID_SOCKET)
				datagram_connect_ctx.newsock = dfunc.Open_Socket(0);

			if (datagram_connect_ctx.newsock == INVALID_SOCKET)
			{
				Datagram_ConnectAsyncSetReason("Open socket failed");
				Datagram_ConnectAsyncStepToNextDriver();
				break;
			}

			net_driverlevel = myDriverLevel;
			datagram_connect_ctx.sock = NET_NewQSocket();
			if (!datagram_connect_ctx.sock)
			{
				Datagram_ConnectAsyncSetReason("No qsocket available");
				Datagram_ConnectAsyncStepToNextDriver();
				break;
			}

			datagram_connect_ctx.sock->driver = myDriverLevel;
			datagram_connect_ctx.sock->socket = datagram_connect_ctx.newsock;
			datagram_connect_ctx.sock->landriver = datagram_connect_ctx.landriver;
			datagram_connect_ctx.sock->proquake_angle_hack = true;
			Con_DWarning("Attempting to use ProQuake angle hack\n");
			q_strlcpy(datagram_connect_ctx.sock->resolvedaddress,
				dfunc.AddrToString(&datagram_connect_ctx.serveraddr, false),
				sizeof(datagram_connect_ctx.sock->resolvedaddress));

			if (dfunc.Connect(datagram_connect_ctx.newsock, &datagram_connect_ctx.serveraddr) == -1)
			{
				Datagram_ConnectAsyncSetReason("Connect request failed");
				Datagram_ConnectAsyncStepToNextDriver();
				break;
			}

			datagram_connect_ctx.attempt = 0;
			datagram_connect_ctx.allowgetchallenge = true;
			datagram_connect_ctx.saw_qw_challenge = false;
			datagram_connect_ctx.reject_reason[0] = '\0';
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_SEND_REQUEST;
			break;
		}

		case DATAGRAM_CONNECT_PHASE_SEND_REQUEST:
			Datagram_ConnectAsyncSendRequest(true);
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE;
			return NET_CONNECT_PENDING;

		case DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE:
			net_landriverlevel = datagram_connect_ctx.landriver;
			while ((ret = dfunc.Read(datagram_connect_ctx.newsock, net_message.data, net_message.maxsize, &readaddr)) > 0)
			{
				if (dfunc.AddrCompare(&readaddr, &datagram_connect_ctx.serveraddr) != 0)
				{
					Con_SafePrintf("wrong reply address\n");
					Con_SafePrintf("Expected: %s | %s\n", dfunc.AddrToString(&datagram_connect_ctx.serveraddr, false), StrAddr(&datagram_connect_ctx.serveraddr));
					Con_SafePrintf("Received: %s | %s\n", dfunc.AddrToString(&readaddr, false), StrAddr(&readaddr));
					continue;
				}

				if (ret < (int)sizeof(int))
					continue;

				net_message.cursize = ret;
				MSG_BeginReading();
				control = BigLong(*((int *)net_message.data));
				MSG_ReadLong();

				if (control == -1)
				{
					char *e;
					const char *s = MSG_ReadString();
					if (!strncmp(s, "challenge ", 10))
					{
						Datagram_SendDPConnectResponse(datagram_connect_ctx.newsock,
							&datagram_connect_ctx.serveraddr, s + 10);
						datagram_connect_ctx.next_resend_time = q_max(
							datagram_connect_ctx.next_resend_time,
							SetNetTime() + DATAGRAM_CONNECT_RESEND_INITIAL);
						continue;
					}
					else if (!strncmp(s, "c", 1) && strtol(s + 1, &e, 0) && !*e)
					{
						datagram_connect_ctx.allowgetchallenge = false;
						datagram_connect_ctx.saw_qw_challenge = true;
						continue;
					}
					else if (!strcmp(s, "accept"))
					{
						Q_memcpy(&datagram_connect_ctx.sock->addr, &datagram_connect_ctx.serveraddr, sizeof(struct qsockaddr));
						datagram_connect_ctx.sock->proquake_angle_hack = false;
						port = 0;
						goto datagram_async_accept;
					}
					else if (!strncmp(s, "reject ", 7))
					{
						datagram_connect_ctx.allowgetchallenge = false;
						Datagram_SaveRejectReason(datagram_connect_ctx.reject_reason,
							sizeof(datagram_connect_ctx.reject_reason), s + 7);
						continue;
					}
					continue;
				}

				if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
					continue;
				if ((control & NETFLAG_LENGTH_MASK) != ret)
					continue;

				ret = MSG_ReadByte();
				if (ret == CCREP_SERVER_INFO)
					continue;
				if (ret == CCREP_REJECT)
				{
					reason = MSG_ReadString();
					Datagram_ConnectAsyncSetReason(reason);
					try_next_driver = true;
					break;
				}
				if (ret != CCREP_ACCEPT)
				{
					Datagram_ConnectAsyncSetReason("Bad Response");
					try_next_driver = true;
					break;
				}

				Q_memcpy(&datagram_connect_ctx.sock->addr, &datagram_connect_ctx.serveraddr, sizeof(struct qsockaddr));
				port = MSG_ReadLong();
				if (msg_badread)
					port = 0;

				if (datagram_connect_ctx.sock->proquake_angle_hack)
				{
					byte mod = (msg_readcount < net_message.cursize) ? MSG_ReadByte() : 0;
					byte ver = (msg_readcount < net_message.cursize) ? MSG_ReadByte() : 0;
					byte flags = (msg_readcount < net_message.cursize) ? MSG_ReadByte() : 0;
					(void)ver;

					if (mod == MOD_PROQUAKE)
					{
						if (flags & PQF_CHEATFREE)
						{
							Datagram_ConnectAsyncSetReason("Server is incompatible");
							try_next_driver = true;
							break;
						}
						if (flags & PQF_IGNOREPORT)
							port = 0;
						datagram_connect_ctx.sock->proquake_angle_hack = true;
					}
					else
					{
						datagram_connect_ctx.sock->proquake_angle_hack = false;
					}
				}

datagram_async_accept:
				if (port)
					dfunc.SetSocketPort(&datagram_connect_ctx.sock->addr, port);

				dfunc.GetNameFromAddr(&datagram_connect_ctx.serveraddr, datagram_connect_ctx.sock->trueaddress);
				q_strlcpy(datagram_connect_ctx.sock->maskedaddress, datagram_connect_ctx.sock->trueaddress,
					sizeof(datagram_connect_ctx.sock->maskedaddress));
				datagram_connect_ctx.sock->lastMessageTime = SetNetTime();

				if (dfunc.Connect(datagram_connect_ctx.newsock, &datagram_connect_ctx.sock->addr) == -1)
				{
					Datagram_ConnectAsyncSetReason("Connect to Game failed");
					try_next_driver = true;
					break;
				}

				Con_Printf("Connection accepted\n");
				m_return_onerror = false;
				NET_PortPingProbe_ClearPendingSocket();
				datagram_connect_ctx.active = false;
				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
				datagram_connect_ctx.newsock = INVALID_SOCKET;
				if (outsock)
				{
					*outsock = datagram_connect_ctx.sock;
					datagram_connect_ctx.sock = NULL;
				}
				return NET_CONNECT_COMPLETE;
			}

			if (try_next_driver || ret == -1)
			{
				if (ret == -1 && !try_next_driver)
					Datagram_ConnectAsyncSetReason("Network Error");
				try_next_driver = false;
				Datagram_ConnectAsyncStepToNextDriver();
				break;
			}

			{
				double now = SetNetTime();
				if ((now - datagram_connect_ctx.attempt_start_time) >= DATAGRAM_CONNECT_ATTEMPT_TIMEOUT)
				{
					int attempts_left = datagram_connect_ctx.total_attempts - datagram_connect_ctx.attempt - 1;
					if (attempts_left > 0)
					{
						Con_SafePrintf("still trying... (%d attempt%s left)\n", attempts_left, attempts_left == 1 ? "" : "s");
						datagram_connect_ctx.attempt++;
						datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_SEND_REQUEST;
						return NET_CONNECT_PENDING;
					}
					if (*datagram_connect_ctx.reject_reason)
						Datagram_ConnectAsyncSetReason(datagram_connect_ctx.reject_reason);
					else if (datagram_connect_ctx.saw_qw_challenge)
						Datagram_ConnectAsyncSetReason("QuakeWorld server");
					else
						Datagram_ConnectAsyncSetReason("No Response");
					Datagram_ConnectAsyncStepToNextDriver();
					break;
				}

				if (now >= datagram_connect_ctx.next_resend_time &&
					(now - datagram_connect_ctx.attempt_start_time) < (DATAGRAM_CONNECT_ATTEMPT_TIMEOUT - DATAGRAM_CONNECT_RESEND_TAIL_GUARD))
				{
					Con_DPrintf("connect: resending handshake (attempt %d/%d, +%.0fms)\n",
						datagram_connect_ctx.attempt + 1,
						datagram_connect_ctx.total_attempts,
						(now - datagram_connect_ctx.attempt_start_time) * 1000.0);
					Datagram_ConnectAsyncSendRequest(false);
				}
			}

			return NET_CONNECT_PENDING;

		default:
			Datagram_ConnectAsyncSetReason("connect failed");
			Datagram_ConnectAsyncFinalizeFailure();
			datagram_connect_ctx.active = false;
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
			if (outreason)
				*outreason = datagram_connect_ctx.reason;
			return NET_CONNECT_FAILED;
		}
	}

	if (!*datagram_connect_ctx.reason)
		Datagram_ConnectAsyncSetReason("connect failed");
	Datagram_ConnectAsyncFinalizeFailure();
	datagram_connect_ctx.active = false;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
	if (outreason)
		*outreason = datagram_connect_ctx.reason;
	return NET_CONNECT_FAILED;
}

qsocket_t *Datagram_Connect (const char *host)
{
	qsocket_t *ret = NULL;
	qboolean resolved = false;
	struct qsockaddr addr;
	int selected_landriver;

	NET_DatagramConnectCancel();

	host = Strip_Port (host);
	if (NET_PortPingProbe_GetPendingTarget(&selected_landriver, &addr) &&
		net_landrivers[selected_landriver].initialized)
	{
		net_landriverlevel = selected_landriver;
		resolved = true;
		Con_DPrintf("Port ping probe: connecting to selected endpoint %s via %s\n",
			dfunc.AddrToString(&addr, false), dfunc.name);
		ret = _Datagram_Connect(&addr);
	}

	if (ret)
	{
		NET_PortPingProbe_ClearPendingSocket();
		return ret;
	}

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (net_landrivers[net_landriverlevel].initialized)
		{
			// see if we can resolve the host name
			// Spike -- moved name resolution to here to avoid extraneous 'could not resolves' when using other address families
			if (dfunc.GetAddrFromName(host, &addr) != -1)
			{
				resolved = true;
				if ((ret = _Datagram_Connect (&addr)) != NULL)
					break;
			}
		}
	}
	NET_PortPingProbe_ClearPendingSocket();
	if (!resolved)
		Con_SafePrintf("Could not resolve %s\n", host);
	return ret;
}

/*
Spike: added this to list more than one ipv4 address (many people are still multi-homed)
*/
int Datagram_QueryAddresses(qhostaddr_t *addresses, int maxaddresses)
{
	int result = 0;
	int save_landriverlevel = net_landriverlevel;
	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;
		if (result == maxaddresses)
			break;
		if (net_landrivers[net_landriverlevel].QueryAddresses)
			result += net_landrivers[net_landriverlevel].QueryAddresses(addresses+result, maxaddresses-result);
	}
	net_landriverlevel = save_landriverlevel;
	return result;
}
