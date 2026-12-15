/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2009-2010 Ozkan Sezer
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

/*
	net.h
	quake's interface to the networking layer
	network functions and data, common to the
	whole engine
*/

#ifndef _QUAKE_NET_H
#define _QUAKE_NET_H


#define	NET_NAMELEN		128	//Spike: extended this for dtls fingerprint info etc.

#include "net_address.h"
#include "net_hostname_cache.h"

#define NET_MAXMESSAGE		65535	/* ericw -- was 32000 */

extern int		DEFAULTnet_hostport;
extern int		net_hostport;

extern cvar_t		hostname;

#define MAX_AUTO_HOSTNAME	16	// same limit as the Setup field and slist column
qboolean NET_HostnameIsAuto (void);
void	NET_BuildAutoHostname (const char *playername, char *out, size_t outsize);
void	NET_SetAutoHostname (const char *playername);

extern	double		net_time;
extern	sizebuf_t	net_message;
extern	int		net_activeconnections;
extern qboolean	 listening; // woods #listens

typedef char qhostaddr_t[NET_NAMELEN];


void	NET_Init (void);
void	NET_Shutdown (void);
void	NET_CancelWebRequests (void); // terminal shutdown: cancel current and future HTTP transfers
void	NET_CancelServerQueries (void); // terminal shutdown: cancel browser ping/player queries
void	NET_AbortExternalIP (void);

struct addrinfo;
struct SDL_AtomicInt;
typedef struct net_ping_sweep_s net_ping_sweep_t;
typedef void (*net_ping_result_fn)(void *context, unsigned int id, int ping,
	const char *resolved, qboolean done);

struct addrinfo *NET_PingResolve(const char *address, int default_port, qboolean numeric_only,
	qboolean *needs_dns);
void NET_PingFreeAddresses(struct addrinfo *addresses);
net_ping_sweep_t *NET_PingCreate(net_ping_result_fn result, void *context);
void NET_PingDestroy(net_ping_sweep_t *sweep);
qboolean NET_PingHasRoom(const net_ping_sweep_t *sweep);
qboolean NET_PingIdle(const net_ping_sweep_t *sweep);
/* Takes ownership of addresses. Results are delivered on the calling thread. */
void NET_PingAdd(net_ping_sweep_t *sweep, unsigned int id, struct addrinfo *addresses);
void NET_PingPoll(net_ping_sweep_t *sweep, double packet_interval);
char *NET_QueryBrowserPlayers(const char *address, int slots, int interval_ms, struct SDL_AtomicInt *stop);

struct qsocket_s	*NET_CheckNewConnections (void);
// returns a new connection number if there is one pending, else -1

struct qsocket_s	*NET_Connect (const char *host);
// called by client to connect to a host.  Returns -1 if not able to

struct qsocket_s	*NET_ConnectNoSlist (const char *host, qboolean skip_datagram);
// connects directly without triggering the synchronous server-list lookup path
const char *NET_ResolveCacheName(const char *host);
// maps a cached server display name to its canonical connect string when available

double NET_QSocketGetTime (const struct qsocket_s *sock);
const char *NET_QSocketGetResolvedAddressString (const struct qsocket_s *sock);
const char *NET_QSocketGetTrueAddressString (const struct qsocket_s *sock);
const char *NET_QSocketGetMaskedAddressStringForDisplay (const struct qsocket_s *sock);
qboolean NET_QSocketGetProQuakeAngleHack (const struct qsocket_s *sock);
int NET_QSocketGetSequenceIn (const struct qsocket_s *sock);
int NET_QSocketGetSequenceOut (const struct qsocket_s *sock);
#define NETDIAG_KIND_LOOP		0 // woods #netgraph
#define NETDIAG_KIND_DATAGRAM	1
#define NETDIAG_KIND_OTHER		2
int NET_QSocketDiag (const struct qsocket_s *sock, int *cansend, int *backlog, double *lastmsg); // woods #netgraph
void NET_QSocketClearPacketLoss(struct qsocket_s *sock);
void NET_QSocketClearUnreliableReceiveMapDrops(struct qsocket_s *sock);
void NET_QSocketRecordUnreliableReceive(struct qsocket_s *sock, unsigned int dropped);
unsigned int NET_QSocketGetUnreliableReceiveMapDrops(const struct qsocket_s *sock);
unsigned int NET_QSocketGetUnreliableReceiveTotalDrops(const struct qsocket_s *sock);
double NET_QSocketGetUnreliableReceiveMapDropWindowSecs(const struct qsocket_s *sock);
int NET_QSocketGetPacketLoss(const struct qsocket_s *sock);
const char *NET_QSocketGetOwnerString(const struct qsocket_s *sock);
void NET_QSocketSetMSS(struct qsocket_s *s, int mss);
void NET_QSocketSetMinPingDelay(struct qsocket_s *s, double delay); // sv_minping: seconds to hold inbound packets
double NET_QSocketGetMinPingDelay(const struct qsocket_s *s);
double NET_QSocketGetMinAckRTT(const struct qsocket_s *s, double wall_now, double max_age);
qboolean NET_QSocketHasSustainedPacketLoss(const struct qsocket_s *s, int min_loss_pct, unsigned int min_samples);
void *NET_QSocketGetReadEvent(const struct qsocket_s *s);
void NET_QSocketResetReadEvent(void);
qboolean NET_QSocketHasPendingRead(const struct qsocket_s *s);

qboolean NET_CanSendMessage (struct qsocket_s *sock);
// Returns true or false if the given qsocket can currently accept a
// message to be transmitted.

//struct qsocket_s *NET_GetServerMessage(void);	//returns data in net_message, qsocket says which client its from //Spike - removed.
void NET_GetServerMessages(void (*GotMessage)(struct qsocket_s *sock));	//get server messages, into a callback.
void NET_PumpSignonServerMessages(void (*GotMessage)(struct qsocket_s *sock));	//pump ACKs and signon traffic between ticks.
void NET_PumpServerAcks(void);	//process reliable ACKs only; hold every client's other packets for the next normal poll.
qboolean NET_WaitForServerActivity(double timeout_seconds);	//wait on listening sockets up to timeout_seconds; true if readable.
qboolean NET_HasPendingReliable(void);	//true if any active server socket has an un-ACKed reliable packet in flight.

int NET_ListAddresses(qhostaddr_t *addresses, int maxaddresses);
//gets a list of public addresses.

int	NET_GetMessage (struct qsocket_s *sock);
// returns data in net_message sizebuf
// returns 0 if no data is waiting
// returns 1 if a message was received
// returns 2 if an unreliable message was received
// returns -1 if the connection died

int	NET_SendMessage (struct qsocket_s *sock, sizebuf_t *data);
int	NET_SendUnreliableMessage (struct qsocket_s *sock, sizebuf_t *data);
// returns 0 if the message connot be delivered reliably, but the connection
//		is still considered valid
// returns 1 if the message was sent properly
// returns -1 if the connection died

int	NET_SendToAll(sizebuf_t *data, double blocktime);
// This is a reliable *blocking* send to all attached clients.

void	NET_Close (struct qsocket_s *sock);
// if a dead connection is returned by a get or send function, this function
// should be called when it is convenient

// Server calls when a client is kicked off for a game related misbehavior
// like an illegal protocal conversation.  Client calls when disconnecting
// from a server.
// A netcon_t number will not be reused until this function is called for it

void	NET_Poll (void);


// Server list related globals:
extern	qboolean	slistInProgress;
extern	qboolean	slistSilent;
extern	enum slistScope_e
{
	SLIST_LOOP,
	SLIST_LAN,
	SLIST_INTERNET,
	SLIST_LOCAL		// woods #localscan -- loopback port sweep, no broadcast
} slistScope;

#define HOSTCACHESIZE	128	// woods #serversmenu

typedef enum { // woods #serversmenu
	SERVER_NAME,
	SERVER_CNAME,
	SERVER_MAP,
	SERVER_USERS,
	SERVER_MAX_USERS
} ServerInfoType;

const char* NET_SlistPrintServerInfo(size_t idx, ServerInfoType type); // woods #serversmenu

extern	size_t		hostCacheCount;

void	NET_Slist_f (void);

// woods #localscan -- probe loopback across a port range for local servers.
// Loopback probes are free, so the range is a constant rather than a cvar; to
// bypass the search entirely just name the address and port
// ("connect 127.0.0.1:26000").
#define NET_LOCALSCAN_PORTS	16

size_t	NET_LocalScan (void);
const char *NET_LocalScan_GetAddress (size_t idx);
void	NET_LocalScan_Print (void);


/* FIXME: driver related, but public:
 */
extern	qboolean	ipv4Available;
extern	qboolean	ipv6Available;
extern	char		my_ipv4_address[NET_NAMELEN];
extern	char		my_ipv6_address[NET_NAMELEN];
void NET_GetPublicIP(char *dst, size_t dstsize); // woods #extip

typedef enum
{
	PORTPINGPROBE_IDLE,
	PORTPINGPROBE_PROBING,
	PORTPINGPROBE_COMPLETED,
	PORTPINGPROBE_ABORT
} portpingprobe_status_t;

qboolean NET_PortPingProbe_IsEnabled(void);
int NET_PortPingProbe_GetMode(void);
portpingprobe_status_t NET_PortPingProbe_GetStatus(void);
int NET_PortPingProbe_GetProgress(void);
qboolean NET_PortPingProbe_Start(const char *connect_addr, qboolean background);
void NET_PortPingProbe_RequestAbort(void);
void NET_PortPingProbe_RequestAbortQuietly(void);
void NET_PortPingProbe_NotifyConnectionChanged(void);
qboolean NET_PortPingProbe_IsPairing(void);
void NET_PortPingProbe_PollPairing(void);
void NET_PortPingProbe_Frame(void);
qboolean NET_PortPingProbe_ConsumeCompleted(const char *connect_addr);

typedef enum
{
	NET_CONNECT_PENDING,
	NET_CONNECT_COMPLETE,
	NET_CONNECT_FAILED
} net_connect_result_t;

qboolean NET_DatagramConnectStart(const char *host);
net_connect_result_t NET_DatagramConnectFrame(struct qsocket_s **outsock, const char **outreason);
void NET_DatagramConnectCancel(void);
qboolean NET_DatagramConnectPending(void);
void NET_DatagramConnectMaintenance(void);

#endif	/* _QUAKE_NET_H */
