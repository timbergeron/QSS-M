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

#include "q_stdinc.h"
#include "arch_def.h"
#include "net_sys.h"
#include "quakedef.h"
#include "q_ctype.h"
#include "net_defs.h"
#include "net_dgrm.h"
#ifdef _WIN32
#include "net_wins.h"
#endif

#include "net_curl.h"

static SDL_AtomicInt net_web_shutting_down;

void NET_CancelWebRequests(void)
{
	SDL_SetAtomicInt(&net_web_shutting_down, 1);
}

CURLcode NET_CurlEasyPerform(CURL *curl)
{
	CURLM *multi;
	CURLMcode status;
	CURLcode result = CURLE_FAILED_INIT;
	CURLMsg *message;
	int running, remaining;

	if (SDL_GetAtomicInt(&net_web_shutting_down))
		return CURLE_ABORTED_BY_CALLBACK;
	multi = curl_multi_init();
	if (!multi)
		return CURLE_OUT_OF_MEMORY;
#ifdef QSSM_APPIMAGE
	{
		const char *cabundle = Sys_GetCABundle();
		if (cabundle)
			curl_easy_setopt(curl, CURLOPT_CAINFO, cabundle);
	}
#endif
	status = curl_multi_add_handle(multi, curl);
	if (status != CURLM_OK)
		goto cleanup;

	/* easy_perform can go a second or more between progress callbacks while
	 * idle. Poll in short slices so all workers can notice quit together,
	 * without changing their progress callbacks or normal transfer timeouts. */
	for (;;)
	{
		if (SDL_GetAtomicInt(&net_web_shutting_down))
		{
			result = CURLE_ABORTED_BY_CALLBACK;
			break;
		}
		status = curl_multi_perform(multi, &running);
		if (status == CURLM_CALL_MULTI_PERFORM)
			continue;
		if (status != CURLM_OK)
			break;
		if (!running)
		{
			while ((message = curl_multi_info_read(multi, &remaining)) != NULL)
				if (message->msg == CURLMSG_DONE && message->easy_handle == curl)
					result = message->data.result;
			break;
		}
#if CURL_AT_LEAST_VERSION(7, 66, 0)
		status = curl_multi_poll(multi, NULL, 0, 50, NULL);
#else
		{
			int numfds = 0;
			Uint64 start = SDL_GetTicks();
			Uint64 elapsed;

			status = curl_multi_wait(multi, NULL, 0, 50, &numfds);
			/* Older curl returns immediately when it has no sockets (DNS,
			 * for example). Avoid spinning a worker at full CPU. */
			elapsed = SDL_GetTicks() - start;
			if (status == CURLM_OK && !numfds && elapsed < 50)
				SDL_Delay((Uint32)(50 - elapsed));
		}
#endif
		if (status != CURLM_OK)
			break;
	}

	curl_multi_remove_handle(multi, curl);
cleanup:
	if (status == CURLM_OUT_OF_MEMORY)
		result = CURLE_OUT_OF_MEMORY;
	curl_multi_cleanup(multi);
	return result;
}

qsocket_t	*net_activeSockets = NULL;
qsocket_t	*net_freeSockets = NULL;
int		net_numsockets = 0;

qboolean	ipv4Available = false;
qboolean	ipv6Available = false;

int		net_hostport;
int		DEFAULTnet_hostport = 26000;

char		my_ipv4_address[NET_NAMELEN];
char		my_ipv6_address[NET_NAMELEN];
static char my_public_ip[NET_NAMELEN] = "UNKNOWN"; // woods #extip
static SDL_Thread *external_ip_thread;
static SDL_Mutex *external_ip_mutex;
static qboolean external_ip_curl_initialized;
static SDL_AtomicInt external_ip_resolved;
static SDL_AtomicInt external_ip_in_flight;
static SDL_AtomicInt external_ip_abort;

qboolean	listening = false; // woods #listens

qboolean	slistInProgress = false;
qboolean	slistSilent = false;
enum slistScope_e	slistScope = SLIST_LOOP;
static double	slistStartTime;
static double	slistActiveTime;
static int		slistLastShown;

static void Slist_Send (void *);
static void Slist_Poll (void *);
static PollProcedure	slistSendProcedure = {NULL, 0.0, Slist_Send};
static PollProcedure	slistPollProcedure = {NULL, 0.0, Slist_Poll};

sizebuf_t	net_message;
int		net_activeconnections		= 0;

int		messagesSent			= 0;
int		messagesReceived		= 0;
int		unreliableMessagesSent		= 0;
int		unreliableMessagesReceived	= 0;

cvar_t	net_messagetimeout = {"net_messagetimeout","300",CVAR_NONE};
cvar_t	net_connectsearch = {"net_connectsearch","1",CVAR_NONE};
cvar_t	net_connecttimeout = {"net_connecttimeout","10",CVAR_NONE};	//this might be a little brief, but we don't have a way to protect against smurf attacks.
cvar_t	net_getdomainname = {"net_getdomainname","0",CVAR_NONE};
cvar_t	net_connectattempts = {"net_connectattempts","3",CVAR_ARCHIVE}; // woods #connectretry
cvar_t	hostname = {"hostname", "UNNAMED", CVAR_SERVERINFO};
cvar_t	net_master_ignore = {"net_master_ignore", "159.196.122.212", CVAR_ARCHIVE};

static char	auto_hostname[MAX_AUTO_HOSTNAME];	// last hostname derived from the player name

/*
===================
NET_HostnameIsAuto

True while nobody has chosen a hostname, so it may follow the player name.
===================
*/
qboolean NET_HostnameIsAuto (void)
{
	return !hostname.string[0] || !strcmp (hostname.string, "UNNAMED") ||
		(auto_hostname[0] && !strcmp (hostname.string, auto_hostname));
}

/*
===================
NET_BuildAutoHostname

"woods" -> "woods (sv)". The suffix is dropped when it would not fit whole,
and default, unreadable or oversized names give "UNNAMED".
===================
*/
void NET_BuildAutoHostname (const char *playername, char *out, size_t outsize)
{
	static const char suffix[] = " (sv)";
	char	name[64];
	size_t	len = 0;
	qboolean readable = false;

	for (; *playername && len < sizeof(name) - 1; playername++)
	{
		unsigned char c = (unsigned char)dequake[(unsigned char)*playername];

		if (c < 32 || c > 126 || c == '"' || c == '\\')
			continue;	// not safe in serverinfo
		if (c == ' ' && !len)
			continue;
		if (q_isalnum (c))
			readable = true;
		name[len++] = (char)c;
	}
	while (len && name[len - 1] == ' ')
		len--;
	name[len] = '\0';

	if (!readable || len >= MAX_AUTO_HOSTNAME || !q_strcasecmp (name, "player"))
		q_strlcpy (out, "UNNAMED", outsize);
	else
		q_snprintf (out, outsize, "%s%s", name,
			len + sizeof(suffix) <= MAX_AUTO_HOSTNAME ? suffix : "");
}

void NET_SetAutoHostname (const char *playername)
{
	NET_BuildAutoHostname (playername, auto_hostname, sizeof(auto_hostname));
	Cvar_SetQuick (&hostname, auto_hostname);
}

// these two macros are to make the code more readable
#define sfunc	net_drivers[sock->driver]
#define dfunc	net_drivers[net_driverlevel]

int		net_driverlevel;

double		net_time;

static size_t WriteCallback(void* contents, size_t size, size_t nmemb, void* userp) // woods #extip
{
	size_t realsize;
	char* buffer = (char*)userp;
	size_t buffer_len = strlen(buffer);
	size_t buffer_remaining = NET_NAMELEN - buffer_len - 1;

	if (size && nmemb > (size_t)-1 / size)
		return 0;
	realsize = size * nmemb;
	if (realsize > buffer_remaining)
		return 0;

	memcpy(buffer + buffer_len, contents, realsize);
	buffer[buffer_len + realsize] = '\0';

	return realsize;
}

static int ExternalIP_AbortCallback(void *clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	(void)clientp;
	(void)dltotal;
	(void)dlnow;
	(void)ultotal;
	(void)ulnow;
	return SDL_GetAtomicInt(&external_ip_abort) ? 1 : 0;
}

static int GetExternalIP(void* data) // woods #extip
{
	CURL* curl;
	CURLcode res;
	char public_ip[NET_NAMELEN] = { 0 };

	(void)data;

	curl = curl_easy_init();
	if (curl) {
		long http_code = 0;
		curl_easy_setopt(curl, CURLOPT_URL, "https://checkip.amazonaws.com");
		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void*)public_ip);
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
		curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ExternalIP_AbortCallback);
		res = NET_CurlEasyPerform(curl);
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
		if (res == CURLE_OK && http_code == 200 && public_ip[0])
		{
			public_ip[strcspn(public_ip, "\r\n")] = '\0';
			if (public_ip[0])
			{
				SDL_LockMutex(external_ip_mutex);
				q_strlcpy(my_public_ip, public_ip, sizeof(my_public_ip));
				SDL_UnlockMutex(external_ip_mutex);
				SDL_SetAtomicInt(&external_ip_resolved, 1);
			}
		}
		curl_easy_cleanup(curl);
	}
	SDL_SetAtomicInt(&external_ip_in_flight, 0);
	return 0;
}

static void NET_StartExternalIPLookup (void)
{
	if (!external_ip_curl_initialized || !external_ip_mutex)
		return;
	if (SDL_GetAtomicInt(&external_ip_resolved) || SDL_GetAtomicInt(&external_ip_in_flight))
		return;
	if (external_ip_thread)
	{
		SDL_WaitThread(external_ip_thread, NULL);
		external_ip_thread = NULL;
	}
	SDL_SetAtomicInt(&external_ip_in_flight, 1);
	external_ip_thread = SDL_CreateThread(GetExternalIP, "ExternalIPThread", NULL); // woods #extip
	if (!external_ip_thread)
	{
		SDL_SetAtomicInt(&external_ip_in_flight, 0);
		Con_DWarning("Unable to create external IP thread: %s\n", SDL_GetError());
	}
}

void NET_AbortExternalIP(void)
{
	SDL_SetAtomicInt(&external_ip_abort, true);
}

void NET_GetPublicIP(char *dst, size_t dstsize)
{
	if (!dst || !dstsize)
		return;
	if (external_ip_mutex)
		SDL_LockMutex(external_ip_mutex);
	q_strlcpy(dst, my_public_ip, dstsize);
	if (external_ip_mutex)
		SDL_UnlockMutex(external_ip_mutex);
}

double SetNetTime (void)
{
	net_time = Sys_DoubleTime();
	return net_time;
}


/*
===================
NET_NewQSocket

Called by drivers when a new communications endpoint is required
The sequence and buffer fields will be filled in properly
===================
*/
qsocket_t *NET_NewQSocket (void)
{
	qsocket_t	*sock;

	if (net_freeSockets == NULL)
		return NULL;

	if (net_activeconnections >= svs.maxclients)
		return NULL;

	// get one from free list
	sock = net_freeSockets;
	net_freeSockets = sock->next;

	// add it to active list
	sock->next = net_activeSockets;
	net_activeSockets = sock;

	sock->isvirtual = false;
	sock->disconnected = false;
	sock->connecttime = net_time;
	sock->resolvedaddress[0] = '\0';
	Q_strcpy (sock->trueaddress,"UNSET ADDRESS");
	Q_strcpy (sock->maskedaddress,"UNSET ADDRESS");
	sock->driver = net_driverlevel;
	sock->socket = 0;
	sock->driverdata = NULL;
	sock->canSend = true;
	sock->sendNext = false;
	sock->lastMessageTime = net_time;
	sock->ackSequence = 0;
	sock->sendSequence = 0;
	sock->unreliableSendSequence = 0;
	sock->sendMessageLength = 0;
	sock->reliable_srtt = 0;
	sock->reliable_rttvar = 0;
	sock->reliable_min_rtt_cur = 0;
	sock->reliable_min_rtt_cur_time = 0;
	sock->reliable_min_rtt_prev = 0;
	sock->reliable_min_rtt_prev_time = 0;
	sock->reliable_rtt_bucket_start = 0;
	sock->reliable_rtt_last_time = 0;
	sock->lastSendWallTime = 0;
	sock->reliable_resends = 0;
	sock->reliable_backoff = 0;
	sock->receiveSequence = 0;
	sock->unreliableReceiveSequence = 0;
	NET_QSocketClearPacketLoss(sock);
	sock->unreliableReceiveDroppedMap = 0;
	sock->unreliableReceiveDroppedTotal = 0;
	sock->unreliableReceiveDroppedMapStart = net_time;
	sock->receiveMessageLength = 0;
	sock->pending_max_datagram = 1024;
	sock->proquake_angle_hack = false;
	sock->minping_delay = 0;
	sock->minping_head = sock->minping_tail = NULL;
	sock->minping_count = sock->minping_bytes = 0;

	return sock;
}


void NET_FreeQSocket(qsocket_t *sock)
{
	qsocket_t	*s;

	NetDiag_SockClosed (sock); // woods #netgraph -- storage is reused; never attribute another socket's traffic
	Datagram_MinPingFreeQueue (sock); // every close path, whatever isvirtual says

	// remove it from active list
	if (sock == net_activeSockets)
		net_activeSockets = net_activeSockets->next;
	else
	{
		for (s = net_activeSockets; s; s = s->next)
		{
			if (s->next == sock)
			{
				s->next = sock->next;
				break;
			}
		}

		if (!s)
			Sys_Error ("NET_FreeQSocket: not active");
	}

	// add it to free list
	sock->next = net_freeSockets;
	net_freeSockets = sock;
	sock->disconnected = true;
}


int NET_QSocketGetSequenceIn (const qsocket_t *s)
{	//returns the last unreliable sequence that was received
	return s->unreliableReceiveSequence-1;
}
int NET_QSocketGetSequenceOut (const qsocket_t *s)
{	//returns the next unreliable sequence that will be sent
	return s->unreliableSendSequence;
}

/*
=================
NET_QSocketDiag -- woods #netgraph

Read-only view of a connection for the netgraph: transport kind, whether a
reliable is in flight, how many reliable bytes are queued, and when the last
message arrived.
=================
*/
int NET_QSocketDiag (const qsocket_t *s, int *cansend, int *backlog, double *lastmsg)
{
	*cansend = s->canSend;
	*backlog = s->sendMessageLength;
	*lastmsg = s->lastMessageTime;
	if (IS_LOOP_DRIVER(s->driver))
		return NETDIAG_KIND_LOOP;
	if (s->driver >= 0 && s->driver < net_numdrivers && !strcmp (net_drivers[s->driver].name, "Datagram"))
		return NETDIAG_KIND_DATAGRAM;
	return NETDIAG_KIND_OTHER;
}
void NET_QSocketClearPacketLoss(qsocket_t *s)
{
	if (!s)
		return;

	memset(s->unreliableReceiveHistory, 0, sizeof(s->unreliableReceiveHistory));
	s->unreliableReceiveHistoryIndex = 0;
	s->unreliableReceiveHistorySamples = 0;
	s->unreliableReceiveHistoryLosses = 0;
}

void NET_QSocketClearUnreliableReceiveMapDrops(qsocket_t *s)
{
	if (s)
	{
		s->unreliableReceiveDroppedMap = 0;
		s->unreliableReceiveDroppedMapStart = net_time;
	}
}

static void NET_QSocketAppendPacketLossSample(qsocket_t *s, qboolean lost)
{
	unsigned int old = 0;

	if (!s)
		return;

	if (s->unreliableReceiveHistorySamples < NET_PACKETLOSS_WINDOW)
		s->unreliableReceiveHistorySamples++;
	else
		old = s->unreliableReceiveHistory[s->unreliableReceiveHistoryIndex];

	if (old && s->unreliableReceiveHistoryLosses > 0)
		s->unreliableReceiveHistoryLosses--;

	s->unreliableReceiveHistory[s->unreliableReceiveHistoryIndex] = lost ? 1 : 0;
	if (lost)
		s->unreliableReceiveHistoryLosses++;

	s->unreliableReceiveHistoryIndex = (s->unreliableReceiveHistoryIndex + 1) & (NET_PACKETLOSS_WINDOW - 1);
}
void NET_QSocketRecordUnreliableReceive(qsocket_t *s, unsigned int dropped)
{
	unsigned int i;

	if (!s)
		return;

	s->unreliableReceiveDroppedMap += dropped;
	s->unreliableReceiveDroppedTotal += dropped;

	if (dropped >= NET_PACKETLOSS_WINDOW)
	{
		memset(s->unreliableReceiveHistory, 1, sizeof(s->unreliableReceiveHistory));
		s->unreliableReceiveHistoryIndex = 0;
		s->unreliableReceiveHistorySamples = NET_PACKETLOSS_WINDOW;
		s->unreliableReceiveHistoryLosses = NET_PACKETLOSS_WINDOW;
	}
	else
	{
		for (i = 0; i < dropped; i++)
			NET_QSocketAppendPacketLossSample(s, true);
	}

	NET_QSocketAppendPacketLossSample(s, false);
}

unsigned int NET_QSocketGetUnreliableReceiveMapDrops(const qsocket_t *s)
{
	return s ? s->unreliableReceiveDroppedMap : 0;
}

unsigned int NET_QSocketGetUnreliableReceiveTotalDrops(const qsocket_t *s)
{
	return s ? s->unreliableReceiveDroppedTotal : 0;
}

double NET_QSocketGetUnreliableReceiveMapDropWindowSecs(const qsocket_t *s)
{
	double elapsed;

	if (!s)
		return 0.0;

	elapsed = net_time - s->unreliableReceiveDroppedMapStart;
	return elapsed > 0.0 ? elapsed : 0.0;
}

int NET_QSocketGetPacketLoss(const qsocket_t *s)
{
	unsigned int samples;

	if (!s || s->unreliableReceiveHistoryLosses == 0 || s->unreliableReceiveHistorySamples == 0)
		return 0;

	samples = q_min(s->unreliableReceiveHistorySamples, NET_PACKETLOSS_WINDOW);
	return CLAMP(0, (int)((s->unreliableReceiveHistoryLosses * 100 + samples - 1) / samples), 100);
}
double NET_QSocketGetTime (const qsocket_t *s)
{
	return s->connecttime;
}


const char *NET_QSocketGetTrueAddressString (const qsocket_t *s)
{
	return s->trueaddress;
}

const char *NET_QSocketGetResolvedAddressString (const qsocket_t *s)
{
	return s ? s->resolvedaddress : "";
}

const char *NET_QSocketGetOwnerString(const qsocket_t *s)
{
	int i;

	if (s && svs.clients && svs.maxclients)
	{
		for (i = 0; i < svs.maxclients; i++)
		{
			client_t *cl = &svs.clients[i];

			if (cl->netconnection == s)
				return cl->name[0] ? cl->name : NET_QSocketGetTrueAddressString(s);
		}
	}

	return s ? NET_QSocketGetTrueAddressString(s) : "unknown";
}

static qboolean NET_FormatMaskedAddressStringForDisplay(const char *addr, char *out, size_t outsize)
{
	const char *scan;
	int a, b, c;
	unsigned int w0, w1, w2, w3;

	if (!addr || !*addr)
		return false;

	for (scan = addr; *scan && *scan != '[' && !isdigit((unsigned char)*scan); scan++)
		;

	if (sscanf(scan, "%d.%d.%d", &a, &b, &c) == 3 &&
		(unsigned int)a <= 255 && (unsigned int)b <= 255 && (unsigned int)c <= 255)
	{
		q_snprintf(out, outsize, "%d.%d.%d.xxx", a, b, c);
		return true;
	}

	if (*scan == '[' && sscanf(scan, "[%x:%x:%x:%x", &w0, &w1, &w2, &w3) == 4)
	{
		q_snprintf(out, outsize, "[%x:%x:%x:%x::]/64", w0, w1, w2, w3);
		return true;
	}

	return false;
}
const char *NET_QSocketGetMaskedAddressStringForDisplay (const qsocket_t *s)
{
	static char buffer[NET_NAMELEN];
	const char *addr;

	if (!s)
		return "unknown";

	if (NET_FormatMaskedAddressStringForDisplay(s->trueaddress, buffer, sizeof(buffer)))
		return buffer;
	if (NET_FormatMaskedAddressStringForDisplay(s->maskedaddress, buffer, sizeof(buffer)))
		return buffer;

	addr = *s->maskedaddress ? s->maskedaddress : s->trueaddress;
	while (*addr == '@')
		addr++;
	q_strlcpy(buffer, addr, sizeof(buffer));

	return buffer;
}
qboolean NET_QSocketGetProQuakeAngleHack(const qsocket_t *s)
{
	if (s && !s->disconnected)
		return s->proquake_angle_hack;
	else
		return false;	//happens with demos
}
void NET_QSocketSetMSS(qsocket_t *s, int mss)
{
	s->pending_max_datagram = mss;
}

// sv_minping: a delay <= 0 flushes anything still held on the next receive poll.
// Only Datagram server connections (isvirtual) hold packets; loopback and ICE
// sockets never do, so a delay there would only ramp up and misreport.
void NET_QSocketSetMinPingDelay(qsocket_t *s, double delay)
{
	if (!s)
		return;
	if (!isfinite(delay) || delay < 0 || !s->isvirtual || IS_LOOP_DRIVER(s->driver))
		delay = 0;
	s->minping_delay = delay;
}

double NET_QSocketGetMinPingDelay(const qsocket_t *s)
{
	return s ? s->minping_delay : 0;
}

double NET_QSocketGetMinAckRTT(const qsocket_t *s, double wall_now, double max_age)
{
	double rtt = 0.0;

	if (!s || s->disconnected || IS_LOOP_DRIVER(s->driver))
		return 0.0;
	if (s->reliable_rtt_last_time <= 0.0 || wall_now < s->reliable_rtt_last_time ||
		wall_now - s->reliable_rtt_last_time > max_age)
		return 0.0;
	if (s->reliable_min_rtt_cur > 0.0 && s->reliable_min_rtt_cur_time > 0.0 &&
		wall_now >= s->reliable_min_rtt_cur_time &&
		wall_now - s->reliable_min_rtt_cur_time <= max_age)
		rtt = s->reliable_min_rtt_cur;
	if (s->reliable_min_rtt_prev > 0.0 && s->reliable_min_rtt_prev_time > 0.0 &&
		wall_now >= s->reliable_min_rtt_prev_time &&
		wall_now - s->reliable_min_rtt_prev_time <= max_age &&
		(rtt <= 0.0 || s->reliable_min_rtt_prev < rtt))
		rtt = s->reliable_min_rtt_prev;
	return rtt;
}

qboolean NET_QSocketHasSustainedPacketLoss(const qsocket_t *s, int min_loss_pct, unsigned int min_samples)
{
	if (!s || s->disconnected || IS_LOOP_DRIVER(s->driver))
		return false;
	if (s->unreliableReceiveHistorySamples < min_samples)
		return false;
	return NET_QSocketGetPacketLoss(s) >= min_loss_pct;
}

#ifndef _WIN32
/* Only Datagram connections own a UDP socket; the others leave the field at 0. */
static qboolean NET_QSocketHasUDPSocket(const qsocket_t *s)
{
	return s && !s->disconnected && !s->isvirtual && s->socket != INVALID_SOCKET &&
		s->driver >= 0 && s->driver < net_numdrivers &&
		!strcmp (net_drivers[s->driver].name, "Datagram");
}
#endif

/* Something Sys_WaitForInputOrEvent can wait on, or NULL. An event handle on
 * Windows, elsewhere the socket descriptor + 1. */
void *NET_QSocketGetReadEvent(const qsocket_t *s)
{
#ifdef _WIN32
	if (!s || s->disconnected || s->isvirtual || IS_LOOP_DRIVER(s->driver))
		return NULL;
	return WINS_GetReadEvent(s->socket);
#else
	return NET_QSocketHasUDPSocket(s) ? (void *)((intptr_t)s->socket + 1) : NULL;
#endif
}

void NET_QSocketResetReadEvent(void)
{
#ifdef _WIN32
	WINS_ResetReadEvent();
#endif
}

qboolean NET_QSocketHasPendingRead(const qsocket_t *s)
{
#ifdef _WIN32
	if (!s || s->disconnected || s->isvirtual || IS_LOOP_DRIVER(s->driver))
		return false;
	return WINS_HasPendingRead(s->socket);
#else
	int avail = 0;
	return NET_QSocketHasUDPSocket(s) && ioctl (s->socket, FIONREAD, &avail) == 0 && avail > 0;
#endif
}

static void NET_UpdateListen (void)
{
	qboolean listening_dgram = listening;

	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].initialized == false)
			continue;

		//QSS-M: don't disable Datagram when ICE is active — we need both.
		//Datagram handles native UDP clients, ICE handles browser WebRTC clients.
		if (!strcmp(net_drivers[net_driverlevel].name, "Datagram"))
			net_drivers[net_driverlevel].listening = listening_dgram;
		else
			net_drivers[net_driverlevel].listening = listening;

		dfunc.Listen (net_drivers[net_driverlevel].listening);
	}
}
static void NET_Listen_f (void)
{
	if (Cmd_Argc () != 2)
	{
		Con_Printf ("\"listen\" is \"%d\"\n", listening ? 1 : 0);
		return;
	}

	listening = Q_atoi(Cmd_Argv(1)) ? true : false;
	NET_UpdateListen();
}


static void MaxPlayers_f (void)
{
	int	n;

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("\"maxplayers\" is \"%d\"\n", svs.maxclients);
		return;
	}

	if (sv.active)
	{
		Con_Printf ("maxplayers can not be changed while a server is running.\n");
		return;
	}

	n = Q_atoi(Cmd_Argv(1));
	if (n < 1)
		n = 1;
	if (n > svs.maxclientslimit)
	{
		n = svs.maxclientslimit;
		Con_Printf ("\"maxplayers\" set to \"%d\"\n", n);
	}

	if ((n == 1) && listening)
		Cbuf_AddText ("listen 0\n");

	if ((n > 1) && (!listening))
		Cbuf_AddText ("listen 1\n");

	svs.maxclients = n;
	if (n == 1)
		Cvar_Set ("deathmatch", "0");
	else
		Cvar_Set ("deathmatch", "1");
}


static void NET_Port_f (void)
{
	int	n;

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("\"port\" is \"%d\"\n", net_hostport);
		return;
	}

	n = Q_atoi(Cmd_Argv(1));
	if (n < 1 || n > 65534)
	{
		Con_Printf ("Bad value, must be between 1 and 65534\n");
		return;
	}

	DEFAULTnet_hostport = n;
	net_hostport = n;

	if (listening)
	{
		// force a change to the new port
		Cbuf_AddText ("listen 0\n");
		Cbuf_AddText ("listen 1\n");
	}
}


static void PrintSlistHeader(void)
{
	Con_Printf("Server          Map             Users\n");
	Con_Printf("--------------- --------------- -----\n");
	slistLastShown = 0;
}


static void PrintSlist(void)
{
	size_t	n;

	for (n = slistLastShown; n < hostCacheCount; n++)
	{
		if (hostcache[n].maxusers)
			Con_Printf("%-15.15s %-15.15s %2u/%2u\n", hostcache[n].name, hostcache[n].map, hostcache[n].users, hostcache[n].maxusers);
		else
			Con_Printf("%-15.15s %-15.15s\n", hostcache[n].name, hostcache[n].map);
	}
	slistLastShown = n;
}


static void PrintSlistTrailer(void)
{
	if (hostCacheCount)
		Con_Printf("== end list ==\n\n");
	else
		Con_Printf("No Quake servers found.\n\n");
}


void NET_Slist_f (void)
{
	if (slistInProgress)
		return;

	if (! slistSilent)
	{
		Con_Printf("Looking for Quake servers...\n");
		PrintSlistHeader();
	}

	slistInProgress = true;
	slistActiveTime = slistStartTime = Sys_DoubleTime();

	SchedulePollProcedure(&slistSendProcedure, 0.0);
	SchedulePollProcedure(&slistPollProcedure, 0.1);

	hostCacheCount = 0;
}




const char* NET_SlistPrintServerInfo (size_t idx, ServerInfoType type) // woods #serversmenu
{
	static char buf[32];

	if (idx >= hostCacheCount) {
		return "";
	}
	switch (type) {
	case SERVER_NAME:
		return hostcache[idx].name;
	case SERVER_CNAME:
		return hostcache[idx].cname;
	case SERVER_MAP:
		return hostcache[idx].map;
	case SERVER_USERS:
		snprintf(buf, sizeof(buf), "%d", hostcache[idx].users);
		return buf;
	case SERVER_MAX_USERS:
		snprintf(buf, sizeof(buf), "%d", hostcache[idx].maxusers);
		return buf;
	default:
		return "";
	}
}

/*
===================
local server scan	// woods #localscan

"connect localhost" sweeps 127.0.0.1 across a port range instead of blindly
poking :26000, so several servers on one machine can all be found. The results
are snapshotted here because hostcache is clobbered by any later slist.
===================
*/

// the sweep also probes a non-default net_hostport, hence the spare slot
#define MAX_LOCALSCAN	(NET_LOCALSCAN_PORTS + 1)

typedef struct
{
	char	name[64];
	char	map[16];
	char	cname[NET_NAMELEN];
	int		users;
	int		maxusers;
	int		port;
} localscan_t;

static localscan_t	localscan_results[MAX_LOCALSCAN];
static size_t		localscan_count;

static int NET_LocalScan_HostPort (const hostcache_t *host)
{
	const net_landriver_t *landriver;
	struct qsockaddr addr;

	if (host->ldriver < 0 || host->ldriver >= net_numlandrivers)
		return 0;
	landriver = &net_landrivers[host->ldriver];
	if (!landriver->GetSocketPort)
		return 0;

	addr = host->addr;
	return landriver->GetSocketPort (&addr);
}

size_t NET_LocalScan (void)
{
	size_t	n, i, j;

	localscan_count = 0;

	if (slistInProgress)
		return 0;

	slistSilent = true;
	slistScope = SLIST_LOCAL;
	NET_Slist_f ();

	while (slistInProgress)
		NET_Poll ();

	for (n = 0; n < hostCacheCount && localscan_count < MAX_LOCALSCAN; n++)
	{
		int port = NET_LocalScan_HostPort (&hostcache[n]);
		localscan_t *result;

		// our own listen server answers too, but connecting to it shuts it down
		if (sv.active && port == net_hostport)
			continue;

		result = &localscan_results[localscan_count++];

		q_strlcpy (result->name, hostcache[n].name, sizeof(result->name));
		q_strlcpy (result->map, hostcache[n].map, sizeof(result->map));
		q_strlcpy (result->cname, hostcache[n].cname, sizeof(result->cname));
		result->users = hostcache[n].users;
		result->maxusers = hostcache[n].maxusers;
		result->port = port;
	}

	// lowest port first, so the numbering stays stable between scans
	for (i = 0; i < localscan_count; i++)
	{
		for (j = i + 1; j < localscan_count; j++)
		{
			if (localscan_results[j].port < localscan_results[i].port)
			{
				localscan_t temp = localscan_results[j];
				localscan_results[j] = localscan_results[i];
				localscan_results[i] = temp;
			}
		}
	}

	return localscan_count;
}

const char *NET_LocalScan_GetAddress (size_t idx)
{
	if (idx >= localscan_count)
		return NULL;
	return localscan_results[idx].cname;
}

void NET_LocalScan_Print (void)
{
	size_t	n;

	Con_Printf ("\nfound ^m%u^m local servers\n\n", (unsigned)localscan_count);

	for (n = 0; n < localscan_count; n++)
	{
		const localscan_t *result = &localscan_results[n];

		if (result->maxusers)
		{
			Con_Printf (" ^m%u^m  %-20.20s %-12.12s %2d/%-2d  %s\n", (unsigned)(n + 1),
						result->name, result->map, result->users, result->maxusers,
						result->cname);
		}
		else
		{
			Con_Printf (" ^m%u^m  %-20.20s %-12.12s        %s\n", (unsigned)(n + 1),
						result->name, result->map, result->cname);
		}
	}

	Con_Printf ("\ntype ^mconnect <number>^m to join one\n\n");
}


static void Slist_Send (void *unused)
{
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		// woods #localmpfix / #localscan -- the loop driver clobbers hostcache[0] with our own server
		if ((slistScope == SLIST_INTERNET || slistScope == SLIST_LOCAL) && IS_LOOP_DRIVER(net_driverlevel))
			continue;
		if (net_drivers[net_driverlevel].initialized == false)
			continue;
		dfunc.SearchForHosts (true);
	}

	if (slistScope == SLIST_LOCAL) // woods #localscan -- loopback replies are instant, one retry is plenty
	{
		if ((Sys_DoubleTime() - slistStartTime) < 0.1)
			SchedulePollProcedure(&slistSendProcedure, 0.15);
		return;
	}

	if ((Sys_DoubleTime() - slistStartTime) < 0.5)
		SchedulePollProcedure(&slistSendProcedure, 0.75);
}


static void Slist_Poll (void *unused)
{
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		// woods #localmpfix / #localscan -- the loop driver clobbers hostcache[0] with our own server
		if ((slistScope == SLIST_INTERNET || slistScope == SLIST_LOCAL) && IS_LOOP_DRIVER(net_driverlevel))
			continue;
		if (net_drivers[net_driverlevel].initialized == false)
			continue;
		if (dfunc.SearchForHosts (false))
			slistActiveTime = Sys_DoubleTime();	//something was sent, reset the timer.
	}

	if (! slistSilent)
		PrintSlist();

	// woods #localscan -- a loopback sweep never has to wait out a LAN round trip
	if ((Sys_DoubleTime() - slistActiveTime) < ((slistScope == SLIST_LOCAL) ? 0.35 : 1.5))
	{
		SchedulePollProcedure(&slistPollProcedure, 0.1);
		return;
	}

	if (! slistSilent)
		PrintSlistTrailer();
	slistInProgress = false;
	slistSilent = false;
	slistScope = SLIST_LOOP;
}


/*
===================
NET_Connect
===================
*/

size_t hostCacheCount = 0;
hostcache_t hostcache[HOSTCACHESIZE];

/*
===================
NET_IsSameConnectionAddress
===================
*/
static qboolean NET_IsSameConnectionAddress(const char *addressString,
	const hostcache_t *cachedHost)
{
	struct qsockaddr address1;
	struct qsockaddr address2;
	const net_landriver_t *landriver;
	net_endpoint_t endpoint;

	if (!addressString || !*addressString || !cachedHost)
		return false;
	if (cachedHost->ldriver < 0 || cachedHost->ldriver >= net_numlandrivers)
		return false;

	landriver = &net_landrivers[cachedHost->ldriver];
	if (!landriver->StringToAddr || !landriver->SetSocketPort || !landriver->AddrCompare)
		return false;
	if (landriver->StringToAddr(addressString, &address1) != 0)
		return false;

	address2 = cachedHost->addr;

	// woods #localscan -- a port the user spelled out has to match. Ports are
	// otherwise ignored so a bare "1.2.3.4" still finds its cached entry, but
	// several servers can share one address (the normal case on localhost) and
	// without this the first of them wins every lookup.
	if (landriver->GetSocketPort &&
		NET_ParseEndpoint(addressString, net_hostport, &endpoint) &&
		endpoint.port_explicit &&
		endpoint.port != landriver->GetSocketPort(&address2))
		return false;

	landriver->SetSocketPort(&address1, 0);
	landriver->SetSocketPort(&address2, 0);
	return (landriver->AddrCompare(&address1, &address2) == 0);
}

qsocket_t *NET_Connect (const char *host)
{
	qsocket_t		*ret;
	size_t				n;
	int				numdrivers = net_numdrivers;

	SetNetTime();

	if (host && *host == 0)
		host = NULL;

	if (host)
	{
		if (q_strcasecmp (host, "local") == 0)
		{
			numdrivers = 1;
			goto JustDoIt;
		}
		if (strchr(host, ':')) //spike: if they specified a port number, don't look it up as just a hostname. its a waste of time
			goto JustDoIt;

		if (hostCacheCount)
		{
			for (n = 0; n < hostCacheCount; n++)
				if (q_strcasecmp (host, hostcache[n].name) == 0 ||
					NET_IsSameConnectionAddress(host, &hostcache[n]))
				{
					host = hostcache[n].cname;
					break;
				}
			if (n < hostCacheCount)
				goto JustDoIt;
		}
	}

	if (net_connectsearch.value || !host)
	{
		slistSilent = host ? true : false;
		NET_Slist_f ();

		while (slistInProgress)
			NET_Poll();
	}

	if (host == NULL)
	{
		char display_address[MAX_SERVER_ADDRESS_LEN * 2];
		if (hostCacheCount != 1)
			return NULL;
		host = hostcache[0].cname;
		NET_HostnameCache_FormatDetailedDisplay(host, net_hostport,
			display_address, sizeof(display_address));
		Con_Printf("Connecting to...\n%s @ %s\n\n", hostcache[0].name, display_address);
	}

	if (hostCacheCount)
	{
		for (n = 0; n < hostCacheCount; n++)
		{
			if (q_strcasecmp (host, hostcache[n].name) == 0 ||
				NET_IsSameConnectionAddress(host, &hostcache[n]))
			{
				host = hostcache[n].cname;
				break;
			}
		}
	}

JustDoIt:
	for (net_driverlevel = 0; net_driverlevel < numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].initialized == false)
			continue;
		ret = dfunc.Connect (host);
		if (ret)
			return ret;
	}

	if (host)
	{
		Con_Printf("\n");
		PrintSlistHeader();
		PrintSlist();
		PrintSlistTrailer();
	}

	return NULL;
}

const char *NET_ResolveCacheName(const char *host)
{
	size_t n;

	if (!host || !*host || !hostCacheCount)
		return host;

	for (n = 0; n < hostCacheCount; n++)
	{
		if (q_strcasecmp(host, hostcache[n].name) == 0 ||
			NET_IsSameConnectionAddress(host, &hostcache[n]))
			return hostcache[n].cname;
	}

	return host;
}

qsocket_t *NET_ConnectNoSlist (const char *host, qboolean skip_datagram)
{
	qsocket_t *ret;
	int numdrivers = net_numdrivers;

	SetNetTime();

	if (!host || !*host)
		return NULL;

	if (q_strcasecmp(host, "local") == 0)
		numdrivers = 1;

	host = NET_ResolveCacheName(host);

	for (net_driverlevel = 0; net_driverlevel < numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].initialized == false)
			continue;
		if (skip_datagram && !q_strcasecmp(net_drivers[net_driverlevel].name, "Datagram"))
			continue;
		ret = dfunc.Connect(host);
		if (ret)
			return ret;
	}

	return NULL;
}


/*
===================
NET_CheckNewConnections
===================
*/
qsocket_t *NET_CheckNewConnections (void)
{
	qsocket_t	*ret;

	SetNetTime();

	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].initialized == false)
			continue;
		if (!IS_LOOP_DRIVER(net_driverlevel) && listening == false)
			continue;
		ret = dfunc.CheckNewConnections ();
		if (ret)
		{
			return ret;
		}
	}

	return NULL;
}

/*
===================
NET_Close
===================
*/
void NET_Close (qsocket_t *sock)
{
	if (!sock)
		return;

	if (sock->disconnected)
		return;

	SetNetTime();

	if (sock->driver < 0 || sock->driver >= net_numdrivers)
	{
		Con_Warning("NET_Close: invalid driver index %d\n", sock->driver);
		NET_FreeQSocket(sock);
		return;
	}

	// call the driver_Close function
	sfunc.Close (sock);

	NET_FreeQSocket(sock);
}


/*
=================
NET_GetMessage

If there is a complete message, return it in net_message

returns 0 if no data is waiting
returns 1 if a message was received
returns -1 if connection is invalid
=================
*/
int	NET_GetMessage (qsocket_t *sock)
{
	int ret;

	if (!sock)
		return -1;

	if (sock->disconnected)
	{
		Con_Printf("NET_GetMessage: disconnected socket\n");
		return -1;
	}

	SetNetTime();

	ret = sfunc.QGetMessage(sock);

	// see if this connection has timed out
	if (ret == 0 && !IS_LOOP_DRIVER(sock->driver))
	{
		if (net_time - sock->lastMessageTime > net_messagetimeout.value)
		{
			NET_Close(sock);
			return -1;
		}
	}

	if (ret > 0)
	{
		if (!IS_LOOP_DRIVER(sock->driver))
		{
			sock->lastMessageTime = net_time;
			if (ret == 1)
				messagesReceived++;
			else if (ret == 2)
				unreliableMessagesReceived++;
		}
	}

	return ret;
}

/*
=================
NET_GetServerMessages

If there is a complete message, return it in net_message via callback.
Callback can be null if we're only getting messages to ensure lower level acks are processed.
=================
*/
static void NET_DiscardServerMessage(struct qsocket_s *sock){};
void NET_GetServerMessages(void (*callback)(struct qsocket_s *sock))
{
	if (!callback)
		callback = NET_DiscardServerMessage;
	SetNetTime();	// sv_minping due times are compared against net_time
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (!net_drivers[net_driverlevel].initialized)
			continue;
		net_drivers[net_driverlevel].QGetAnyMessages(callback);
	}
}

void NET_PumpSignonServerMessages(void (*callback)(struct qsocket_s *sock))
{
	int saved_driverlevel = net_driverlevel;
	if (!callback)
		callback = NET_DiscardServerMessage;
	SetNetTime();
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (!net_drivers[net_driverlevel].initialized)
			continue;
		if (net_drivers[net_driverlevel].QGetAnyMessages == Datagram_GetAnyMessages)
			Datagram_PumpSignonMessages(callback);
	}
	net_driverlevel = saved_driverlevel;
}

void NET_PumpServerAcks(void)
{
	// can run nested inside a driver's poll (rcon changelevel); the caller's
	// loop index must survive, or a connection it accepts next would get a
	// past-the-end driver in NET_NewQSocket
	int saved_driverlevel = net_driverlevel;
	SetNetTime();
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (!net_drivers[net_driverlevel].initialized)
			continue;
		if (net_drivers[net_driverlevel].QGetAnyMessages == Datagram_GetAnyMessages)
			Datagram_PumpAcks(NET_DiscardServerMessage);
	}
	net_driverlevel = saved_driverlevel;
}

qboolean NET_HasPendingReliable(void)
{
	return Datagram_HasPendingReliable();
}

qboolean NET_WaitForServerActivity(double timeout_seconds)
{
	if (timeout_seconds <= 0.0)
		return false;
	SetNetTime();
	return Datagram_WaitForServerActivity(timeout_seconds);
}

/*
Spike: This function is for the menus+status command
Just queries each driver's public addresses (which often requires system-specific calls)
*/
int NET_ListAddresses(qhostaddr_t *addresses, int maxaddresses) // woods
{
	int result = 0;

	if (!addresses || maxaddresses <= 0)
		return 0;

	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		int new_addresses;
		void* query_func;

		// Skip if driver not initialized
		if (!net_drivers[net_driverlevel].initialized)
			continue;

		// Skip if no query function (normal for some drivers like Loopback)
		query_func = (void*)net_drivers[net_driverlevel].QueryAddresses;
		if (!query_func || (uintptr_t)query_func < 0x10000)
			continue;

		new_addresses = net_drivers[net_driverlevel].QueryAddresses(
			addresses + result,
			maxaddresses - result
		);

		if (new_addresses < 0) {
			Con_DPrintf("Warning: Failed to query addresses for driver %s\n",
				net_drivers[net_driverlevel].name);
			continue;
		}

		result += new_addresses;
	}
	return result;
}

#if defined(__APPLE__) || defined(__linux__)
#include <ifaddrs.h>
#include <net/if.h>

int Unix_QueryAddresses(qhostaddr_t* addresses, int maxaddresses) // woods #extip
{
	struct ifaddrs* ifaddr, * ifa;
	int family;
	int count = 0;

	if (getifaddrs(&ifaddr) == -1) {
		perror("getifaddrs");
		return 0;
	}

	for (ifa = ifaddr; ifa != NULL && count < maxaddresses; ifa = ifa->ifa_next) {
		if (ifa->ifa_addr == NULL)
			continue;

		family = ifa->ifa_addr->sa_family;

		// Skip loopback interfaces
		if (ifa->ifa_flags & IFF_LOOPBACK)
			continue;

		// Only interested in IPv4 addresses (use AF_INET6 for IPv6)
		if (family == AF_INET) {
			char host[NI_MAXHOST];

			if (getnameinfo(ifa->ifa_addr, sizeof(struct sockaddr_in),
				host, sizeof(host), NULL, 0, NI_NUMERICHOST) != 0) {
				continue;
			}

			// Store the address directly into addresses[count]
			q_strlcpy(addresses[count], host, NET_NAMELEN);
			count++;
		}
	}

	freeifaddrs(ifaddr);
	return count;
}
#endif

/*
==================
NET_SendMessage

Try to send a complete length+message unit over the reliable stream.
returns 0 if the message cannot be delivered reliably, but the connection
		is still considered valid
returns 1 if the message was sent properly
returns -1 if the connection died
==================
*/
int NET_SendMessage (qsocket_t *sock, sizebuf_t *data)
{
	int		r;

	if (!sock)
		return -1;

	if (sock->disconnected)
	{
		Con_Printf("NET_SendMessage: disconnected socket\n");
		return -1;
	}

	SetNetTime();
	r = sfunc.QSendMessage(sock, data);
	if (r == 1 && !IS_LOOP_DRIVER(sock->driver))
		messagesSent++;

	return r;
}


int NET_SendUnreliableMessage (qsocket_t *sock, sizebuf_t *data)
{
	int		r;

	if (!sock)
		return -1;

	if (sock->disconnected)
	{
		Con_Printf("NET_SendMessage: disconnected socket\n");
		return -1;
	}

	SetNetTime();
	r = sfunc.SendUnreliableMessage(sock, data);
	if (r == 1 && !IS_LOOP_DRIVER(sock->driver))
		unreliableMessagesSent++;

	return r;
}


/*
==================
NET_CanSendMessage

Returns true or false if the given qsocket can currently accept a
message to be transmitted.
==================
*/
qboolean NET_CanSendMessage (qsocket_t *sock)
{
	if (!sock)
		return false;

	if (sock->disconnected)
		return false;

	SetNetTime();

	return sfunc.CanSendMessage(sock);
}


// Return the number of undelivered messages, including connections lost during the wait.
int NET_SendToAll (sizebuf_t *data, double blocktime)
{
	double start;
	int i, count = 0, failed = 0;
	qboolean msg_init[MAX_SCOREBOARD];
	qboolean msg_sent[MAX_SCOREBOARD];
	qsocket_t *connections[MAX_SCOREBOARD];

	for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
	{
		connections[i] = host_client->netconnection;
		msg_init[i] = msg_sent[i] = true;
		if (!connections[i] || !host_client->active)
			continue;
		if (IS_LOOP_DRIVER(connections[i]->driver))
		{
			if (NET_SendMessage (connections[i], data) != 1)
				failed++;
			continue;
		}
		count++;
		msg_init[i] = msg_sent[i] = false;
	}

	start = Sys_DoubleTime ();
	while (count)
	{
		double remaining;
		count = 0;
		SetNetTime ();
		// Progress transport ACKs/retransmits (including ICE), without parsing gameplay messages.
		NET_GetServerMessages (NULL);

		for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
		{
			if (msg_sent[i])
				continue;
			// The receive pump can drop a timed-out client. Do not wait five
			// seconds on its cleared socket, or send to a replacement connection.
			if (!host_client->active || host_client->netconnection != connections[i] ||
				connections[i]->disconnected)
			{
				msg_sent[i] = true;
				failed++;
				continue;
			}
			if (!msg_init[i])
			{
				if (NET_CanSendMessage (connections[i]))
				{
					if (NET_SendMessage (connections[i], data) < 0)
					{
						msg_sent[i] = true;
						failed++;
						continue;
					}
					msg_init[i] = true;
				}
			}
			else if (NET_CanSendMessage (connections[i]))
				msg_sent[i] = true;
			if (!msg_sent[i])
				count++;
		}
		remaining = blocktime - (Sys_DoubleTime () - start);
		if (!count || remaining <= 0)
			break;
		// Yield between ACK polls, bounded by the original delivery deadline.
		SDL_DelayNS ((Uint64)ceil (q_min (remaining, 0.001) * 1000000000.0));
	}
	return count + failed;
}

void IP_f (void) // woods #extip
{
	int numaddresses;
	qhostaddr_t addresses[16];
	char buf[MAX_OSPATH];
	char public_ip[NET_NAMELEN];
	int argc = Cmd_Argc();

	numaddresses = NET_ListAddresses(addresses, sizeof(addresses) / sizeof(addresses[0]));

	if (argc >= 2)
	{
		const char* arg = Cmd_Argv(1);

		if (!q_strcasecmp(arg, "ext"))
		{
			NET_StartExternalIPLookup();
			NET_GetPublicIP(public_ip, sizeof(public_ip));
			if (SDL_GetAtomicInt(&external_ip_in_flight) && !strcmp(public_ip, "UNKNOWN"))
			{
				Con_Printf("\nexternal IP lookup in progress; run 'ip ext' again shortly\n\n");
				return;
			}
			if (!Clipboard_SetText(public_ip))
				Con_Printf("\nclipboard copy failed: %s\n\n", SDL_GetError());
			else
				Con_Printf("\nexternal IP copied to clipboard: ^m%s^m\n\n", public_ip);
			return;

		}
		else if (!q_strcasecmp(arg, "local"))
		{
			if (numaddresses > 0 && addresses[0][0] != '\0')
			{
				strncpy(buf, addresses[0], sizeof(buf) - 1);
				buf[sizeof(buf) - 1] = '\0';

				if (!Clipboard_SetText(buf))
					Con_Printf("\nclipboard copy failed: %s\n\n", SDL_GetError());
				else
					Con_Printf("\nlocal IP copied to clipboard: ^m%s^m\n\n", buf);
				return;
			}
			else
				Con_Printf("\nno local IP addresses found\n\n");

			return;
		}
		else
		{
			Con_Printf("\ninvalid argument. usage:\n");
			Con_Printf("  ip                    - display local and external IPs\n");
			Con_Printf("  ip ext                - copy external IP to clipboard\n");
			Con_Printf("  ip local              - copy local IP to clipboard\n\n");
			return;
		}
	}

	NET_StartExternalIPLookup();
	NET_GetPublicIP(public_ip, sizeof(public_ip));

	if (numaddresses == 0 || addresses[0][0] == '\0')
		Con_Printf("\n\nlocal:    UNKNOWN\n");
	else
		Con_Printf("\n\nlocal:    ^m%s^m\n", addresses[0]);

	if (SDL_GetAtomicInt(&external_ip_in_flight) && !strcmp(public_ip, "UNKNOWN"))
		Con_Printf("external: ^mlooking up... (run 'ip' again shortly)^m\n\n");
	else
		Con_Printf("external: ^m%s^m\n\n", public_ip);
}

//=============================================================================

/*
====================
NET_Init
====================
*/

void NET_Init (void)
{
	int			i;
	qsocket_t	*s;

	SDL_SetAtomicInt(&net_web_shutting_down, 0);

#ifndef NDEBUG
	NET_Address_RunSelfTests();
#endif

	i = COM_CheckParm ("-port");
	if (!i)
		i = COM_CheckParm ("-udpport");

	if (i)
	{
		if (i < com_argc-1)
			DEFAULTnet_hostport = Q_atoi (com_argv[i+1]);
		else
			Sys_Error ("NET_Init: you must specify a number after -port");
	}
	net_hostport = DEFAULTnet_hostport;

	net_numsockets = svs.maxclientslimit;
	if (cls.state != ca_dedicated)
		net_numsockets++;
	if (COM_CheckParm("-listen") || cls.state == ca_dedicated)
		listening = true;

	SetNetTime();

	for (i = 0; i < net_numsockets; i++)
	{
		s = (qsocket_t *)Hunk_AllocName(sizeof(qsocket_t), "qsocket");
		s->next = net_freeSockets;
		net_freeSockets = s;
		s->disconnected = true;
	}

	// allocate space for network message buffer
	SZ_Alloc (&net_message, NET_MAXMESSAGE);

	Cvar_RegisterVariable (&net_messagetimeout);
	Cvar_RegisterVariable (&net_connectsearch);
	Cvar_RegisterVariable (&net_connecttimeout);
	Cvar_RegisterVariable (&net_getdomainname);
	Cvar_RegisterVariable (&net_connectattempts); // woods #connectretry
	Cvar_RegisterVariable (&hostname);
	Cvar_RegisterVariable (&net_master_ignore);

	Cmd_AddCommand ("slist", NET_Slist_f);
	Cmd_AddCommand ("listen", NET_Listen_f);
	Cmd_AddCommand ("maxplayers", MaxPlayers_f);
	Cmd_AddCommand ("port", NET_Port_f);
	Cmd_AddCommand ("ip", IP_f); // woods #extip

	// initialize all the drivers
	for (i = net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].Init() == -1)
			continue;
		i++;
		net_drivers[net_driverlevel].initialized = true;

#if defined(__APPLE__) || defined(__linux__)
		if (strcmp(net_drivers[net_driverlevel].name, "Datagram") == 0) // woods #extip
			net_drivers[net_driverlevel].QueryAddresses = Unix_QueryAddresses;
#endif
	}
	NET_UpdateListen();

	/* Loop_Init() returns -1 for dedicated server case,
	 * therefore the i == 0 check is correct */
	if (i == 0
			&& cls.state == ca_dedicated
	   )
	{
		Sys_Error("Network not available!");
	}

	if (*my_ipv4_address)
	{
		Con_DPrintf("IPv4 address %s\n", my_ipv4_address);
	}
	if (*my_ipv6_address)
	{
		Con_DPrintf("IPv6 address %s\n", my_ipv6_address);
	}

	SDL_SetAtomicInt(&external_ip_abort, false);
	SDL_SetAtomicInt(&external_ip_resolved, 0);
	SDL_SetAtomicInt(&external_ip_in_flight, 0);
	q_strlcpy(my_public_ip, "UNKNOWN", sizeof(my_public_ip));
	if (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK) // woods #libcurl
	{
		external_ip_curl_initialized = true;
		external_ip_mutex = SDL_CreateMutex();
		if (!external_ip_mutex)
			Con_DWarning("Unable to create external IP mutex: %s\n", SDL_GetError());
		else if (!isDedicated)
			NET_StartExternalIPLookup();
	}
	else
		Con_DWarning("Unable to initialize libcurl\n");
}

/*
====================
NET_Shutdown
====================
*/

void NET_Shutdown (void)
{
	qsocket_t	*sock;

	NET_CancelWebRequests();
	NET_CancelServerQueries();
	NET_AbortExternalIP();
	M_ServerList_ShutdownPingThreads();
	M_ServerList_ShutdownApiFetch();
	if (external_ip_thread)
	{
		SDL_WaitThread(external_ip_thread, NULL);
		external_ip_thread = NULL;
	}
	if (external_ip_curl_initialized)
	{
		curl_global_cleanup(); // woods #libcurl
		external_ip_curl_initialized = false;
	}
	if (external_ip_mutex)
	{
		SDL_DestroyMutex(external_ip_mutex);
		external_ip_mutex = NULL;
	}

	SetNetTime();

	for (sock = net_activeSockets; sock; sock = sock->next)
		NET_Close(sock);

//
// shutdown the drivers
//
	for (net_driverlevel = 0; net_driverlevel < net_numdrivers; net_driverlevel++)
	{
		if (net_drivers[net_driverlevel].initialized == true)
		{
			net_drivers[net_driverlevel].Shutdown ();
			net_drivers[net_driverlevel].initialized = false;
		}
	}
}


static PollProcedure *pollProcedureList = NULL;

void NET_Poll(void)
{
	PollProcedure *pp;

	SetNetTime();

	for (pp = pollProcedureList; pp; pp = pp->next)
	{
		if (pp->nextTime > net_time)
			break;
		pollProcedureList = pp->next;
		pp->procedure(pp->arg);
	}
}


void SchedulePollProcedure(PollProcedure *proc, double timeOffset)
{
	PollProcedure *pp, *prev;

	proc->nextTime = Sys_DoubleTime() + timeOffset;
	for (pp = pollProcedureList, prev = NULL; pp; pp = pp->next)
	{
		if (pp->nextTime >= proc->nextTime)
			break;
		prev = pp;
	}

	if (prev == NULL)
	{
		proc->next = pollProcedureList;
		pollProcedureList = proc;
		return;
	}

	proc->next = pp;
	prev->next = proc;
}
