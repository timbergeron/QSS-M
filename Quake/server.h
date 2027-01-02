/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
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

#ifndef _QUAKE_SERVER_H
#define _QUAKE_SERVER_H

// server.h

#define PWARN_GIVE				(1<<0) // woods - #resurrect #give
#define PWARN_RESURRECT_INVULN	(1<<1) // woods - #resurrect effect cleanup

typedef struct
{
	int			maxclients;
	int			maxclientslimit;
	struct client_s	*clients;		// [maxclients]
	int			serverflags;		// episode completion information
	qboolean	changelevel_issued;	// cleared when at SV_SpawnServer

	char serverinfo[8192];

	double		download_chunkcredit;
	double		download_chunkcredit_time;
	unsigned int download_chunkcursor;
} server_static_t;

//=============================================================================

#define MAX_SIGNON_BUFFERS 256

typedef enum {ss_loading, ss_active} server_state_t;

typedef struct
{
	qboolean	active;				// false if only a net client

	qboolean	paused;
	qboolean	loadgame;			// handle connections specially
	qboolean	nomonsters;			// woods #nomonsters (ironwail) -- server started with 'nomonsters' cvar active
	qboolean	showflags;			// woods #showflags -- server started with single-player CTF flag fallback active

	int			lastcheck;			// used by PF_checkclient
	double		lastchecktime;

	qcvm_t		qcvm;				// Spike: entire qcvm state

	char		name[64];			// map name
	char		modelname[64];		// maps/<name>.bsp, for model_precache[0]
	const char	*model_precache[MAX_MODELS];	// may be full; bound scans by MAX_MODELS
	struct qmodel_s	*models[MAX_MODELS];
	const char	*sound_precache[MAX_SOUNDS];	// may be full; bound scans by MAX_SOUNDS
	const char	*lightstyles[MAX_LIGHTSTYLES];
	char		*lightstylecopies[MAX_LIGHTSTYLES];	// malloced copies of the strings QC set, freed by Host_ClearMemory
	char		*modelprecachecopies[MAX_MODELS];	// malloced copies of precached names, freed by Host_ClearMemory
	char		*soundprecachecopies[MAX_SOUNDS];
	server_state_t	state;			// some actions are only valid during load

	sizebuf_t	datagram;
	byte		datagram_buf[MAX_DATAGRAM];

	sizebuf_t	reliable_datagram;	// copied to all clients at end of frame
	byte		reliable_datagram_buf[MAX_DATAGRAM];

	sizebuf_t	*signon;
	int			num_signon_buffers;
	sizebuf_t	*signon_buffers[MAX_SIGNON_BUFFERS];

	unsigned	protocol; //johnfitz
	unsigned	protocolflags;

	sizebuf_t	multicast;	// selectively copied to clients by the multicast builtin
	byte		multicast_buf[MAX_DATAGRAM];

	const char	*particle_precache[MAX_PARTICLETYPES];	// NULL terminated

	entity_state_t	*static_entities;
	int			num_statics;
	int			max_statics;

	struct ambientsound_s
	{
		vec3_t origin;
		unsigned int soundindex;
		float volume;
		float attenuation;
	}			*ambientsounds;
	int			num_ambients;
	int			max_ambients;

	struct svcustomstat_s
	{
		int idx;
		int type;
		int fld;
		eval_t *ptr;
	} customstats[MAX_CL_STATS*2];	//strings or numeric...
	size_t numcustomstats;

	char		lastsave[MAX_OSPATH]; // woods #autoload (iw)
	qboolean	autoloading; // woods #autoload (iw)

	struct
	{
		char name[24];
		vec3_t origin, angles;
	} position_marks[8];

	struct
	{
		float	secret_boost;
		float	prev_health;
		int		prev_secrets;
		double	time;
		double	hurt_time;
		double	shoot_time;
		double	cheat;
		qboolean nomonsters_warned;
	}			autosave; // woods #autosave (iw)

	qboolean skyroom_pos_known;
	vec4_t skyroom_pos;

	unsigned	map_crc_quick; // woods #mapcrc - CRC of first 4KB of map file
	unsigned	map_crc_full;// woods #mapcrc - CRC of entire map file
} server_t;


#define	NUM_PING_TIMES		16
#define	NUM_BASIC_SPAWN_PARMS		16
#define	NUM_TOTAL_SPAWN_PARMS		64

enum sendsignon_e
{
	PRESPAWN_DONE,
	PRESPAWN_FLUSH=1,
//	PRESPAWN_SERVERINFO,
	PRESPAWN_MODELS,
	PRESPAWN_SOUNDS,
	PRESPAWN_PARTICLES,
	PRESPAWN_BASELINES,
	PRESPAWN_STATICS,
	PRESPAWN_AMBIENTS,
	PRESPAWN_SIGNONBUFS,
	PRESPAWN_SIGNONMSG,
};

enum client_signon_phase_e
{
	CLIENT_SIGNON_NONE,
	CLIENT_SIGNON_SERVERINFO_PENDING,
	CLIENT_SIGNON_WAIT_PRESPAWN,
	CLIENT_SIGNON_PRESPAWN_BUILDING,
	CLIENT_SIGNON_PRESPAWN_PENDING,
	CLIENT_SIGNON_WAIT_SPAWN,
	CLIENT_SIGNON_SPAWN_BUILDING,
	CLIENT_SIGNON_SPAWN_PENDING,
	CLIENT_SIGNON_WAIT_BEGIN,
	CLIENT_SIGNON_COMPLETE,
};

#define SV_ANTILAG_MAX_HISTORY 0.5 // never rewind through an extended ack stall

typedef struct laggedentinfo_s
{
	qboolean present;
	unsigned int entnum;
	unsigned int epoch;
	int solid;
	double sampletime;
	vec3_t origin;
	vec3_t angles;
	vec3_t mins;
	vec3_t maxs;
} laggedentinfo_t;

typedef struct client_s
{
	qboolean		active;				// false = client is free
	qboolean		spawned;			// false = don't send datagrams (set when client acked the first entities)
	qboolean		dropasap;			// has been told to go to another level
	enum sendsignon_e	sendsignon;			// only valid before spawned
	enum client_signon_phase_e signon_phase;	// client command progress for the current map
	qboolean		spawnprepared;		// final spawn response has already been queued
	qboolean		signon_download;	// asked for a download during this signon, so it is waiting on reliable replies
	int				signonidx;
	unsigned int	signon_sounds;		//
	unsigned int	signon_models;		//

	double			last_message;		// reliable messages must be sent
										// periodically

	struct qsocket_s *netconnection;	// communications handle

	usercmd_t		cmd;				// movement
	vec3_t			wishdir;			// intended motion calced from cmd

	sizebuf_t		message;			// can be added to at any time,
										// copied and clear once per frame
	byte			msgbuf[MAX_MSGLEN];
	sizebuf_t		signon_preamble;	// reliable data ordered before signon_response
	sizebuf_t		signon_response;	// isolated final spawn response, or a serverinfo still waiting to be sent
	edict_t			*edict;				// EDICT_NUM(clientnum+1)
	unsigned int	antilag_epoch;		// changes whenever old collision history becomes invalid
	qboolean		antilag_alive;		// tracks death/respawn transitions even at the same origin
	char			name[32];			// for printing to other people
	char			desired_name[32];	// preferred name without duplicate prefix
	int				colors;

	float			ping_times[NUM_PING_TIMES];
	int				num_pings;			// ping_times[num_pings%NUM_PING_TIMES]

// spawn parms are carried from level to level
	float			spawn_parms[NUM_TOTAL_SPAWN_PARMS];

// client known data for deltas
	int				old_frags;

	sizebuf_t		datagram;
	byte			datagram_buf[MAX_DATAGRAM];

	unsigned int	limit_entities;		//vanilla is 600
	unsigned int	limit_unreliable;	//max allowed size for unreliables
	unsigned int	limit_reliable;		//max (total) size of a reliable message.
	unsigned int	limit_models;		//
	unsigned int	limit_sounds;		//

	qboolean		pextknown;
	unsigned int	protocol_pext1;
	unsigned int	protocol_pext2;
	unsigned int	resendstatsnum[MAX_CL_STATS/32];	//the stats which need to be resent.
	unsigned int	resendstatsstr[MAX_CL_STATS/32];	//the stats which need to be resent.
	int				oldstats_i[MAX_CL_STATS];		//previous values of stats. if these differ from the current values, reflag resendstats.
	float			oldstats_f[MAX_CL_STATS];		//previous values of stats. if these differ from the current values, reflag resendstats.
	char			*oldstats_s[MAX_CL_STATS];
	struct entity_num_state_s{
		unsigned int num;	//ascending order, there can be gaps.
		entity_state_t state;
	} *previousentities;
	size_t numpreviousentities;
	size_t maxpreviousentities;
	unsigned int snapshotresume;
	unsigned int *pendingentities_bits;	//UF_ flags for each entity
	size_t numpendingentities;	//realloc if too small
	unsigned int *pendingcsqcentities_bits;	//SendFlags bitflags for each entity
					#define	SENDFLAG_PRESENT	0x80000000u	//tracks that we previously sent one of these ents (resulting in a remove if the ent gets remove()d).
					#define	SENDFLAG_REMOVE		0x40000000u	//for packetloss to signal that we need to resend a remove.
					#define	SENDFLAG_USABLE		0x00ffffffu	//SendFlags bits that the qc is actually able to use (don't get confused if the mod uses SendFlags=-1).
	size_t numpendingcsqcentities;	//realloc if too small
	struct deltaframe_s
	{	//quick overview of how this stuff actually works:
		//when the server notices a gap in the ack sequence, we walk through the dropped frames and reflag everything that was dropped.
		//if the server isn't tracking enough frames, then we just treat those as dropped;
		//small note: when an entity is new, it re-flags itself as new for the next packet too, this reduces the immediate impact of packetloss on new entities.
		//reflagged state includes stats updates, entity updates, and entity removes.
		int				sequence;	//to see if its stale
		float			timestamp;	
		unsigned int	resendstatsnum[MAX_CL_STATS/32];
		unsigned int	resendstatsstr[MAX_CL_STATS/32];
		struct
		{
			unsigned int num;
			unsigned int ebits;
			unsigned int csqcbits;
		} *ents;
		int numents;	//doesn't contain an entry for every entity, just ones that were sent this frame. no 0 bits
		int maxents;
		laggedentinfo_t *laggedplayers;
		size_t numlaggedplayers;
		size_t maxlaggedplayers;
		double laggedtime;
	} *frames;
	size_t numframes;	//preallocated power-of-two
	int lastacksequence;
	laggedentinfo_t *laggedents;
	size_t numlaggedents;
	size_t maxlaggedents;
	int lastmovemessage;
	double lastmovetime;
	qboolean usingpmove;	//using the SV_RunClientCommand entrypoint, or getting pmove thrust upon them serverside (disables sv_user.c+movetype stuff, enables provides pmove hints to the client)
	qboolean nq_onground;	//previous legacy NQ physics ground state; must remain per-client
	qboolean forceunderwater;	// QuakeC raised waterlevel to fully submerged.
	qboolean sent_forceunderwater;	// Last override queued for this client.

	char userinfo[1024];	//spike -- for csqc to (ab)use.
	unsigned char chat_ignore[(MAX_SCOREBOARD + 7) / 8];
	client_voip_t voip;	//spike -- for voip
	struct
	{
		char name[MAX_QPATH];
		FILE *file;
		qboolean chunked;
		qboolean started;	//actually sending
		unsigned int startpos;	//within the pak, so we don't break stuff when seeking
		unsigned int size;
		unsigned int sendpos;	//file offset we last tried sending
		unsigned int ackpos;	//if they don't ack this properly, we restart sending from here instead.
		unsigned int chunkqueue[DL_MAX_CHUNK_QUEUE];
		unsigned int chunkqueue_head;
		unsigned int chunkqueue_count;
		//for more speed, the server should build a collection of blocks to track which parts were actually acked, thereby avoiding redundant resends, but in the intererest of simplicity...
	} download;
	qboolean		knowntoqc;			// putclientinserver was called
	qboolean		csqcactive;			// its prepared to accept csqc entities.
	int				powerup_warn_flags;	// woods - #resurrect #give powerup state flags
	qboolean		give_infinite_ammo;	// woods - #give infinite
	double			coop_goto_next_time; // woods #goto - realtime throttle
	qboolean		modvote_motd_shown;	// one-time per connection join message
	qboolean		modvote_motd_active;	// join centerprint currently active
	qboolean		modvote_motd_centerprint_suppressed; // QC used centerprint; keep join MOTD off that channel
	qboolean		modvote_motd_input_seen; // move/fire attempted since join motd appeared
	double			modvote_motd_start_time;
	double			modvote_motd_next_refresh_time;
} client_t;


//=============================================================================

// edict->movetype values
#define	MOVETYPE_NONE			0		// never moves
#define	MOVETYPE_ANGLENOCLIP	1
#define	MOVETYPE_ANGLECLIP		2
#define	MOVETYPE_WALK			3		// gravity
#define	MOVETYPE_STEP			4		// gravity, special edge handling
#define	MOVETYPE_FLY			5
#define	MOVETYPE_TOSS			6		// gravity
#define	MOVETYPE_PUSH			7		// no clip to world, push and crush
#define	MOVETYPE_NOCLIP			8
#define	MOVETYPE_FLYMISSILE		9		// extra size to monsters
#define	MOVETYPE_BOUNCE			10
#define	MOVETYPE_EXT_BOUNCEMISSILE	11		// ifdefed out in the vanilla code, stomped on by 2021 rerelease gibs
#define MOVETYPE_EXT_FOLLOW		12

// edict->solid values
#define	SOLID_NOT				0		// no interaction with other objects
#define	SOLID_TRIGGER			1		// touch on edge, but not blocking
#define	SOLID_BBOX				2		// touch on edge, block
#define	SOLID_SLIDEBOX			3		// touch on edge, but not an onground
#define	SOLID_BSP				4		// bsp clip, touch on edge, block
#define SOLID_EXT_CORPSE		5		// passes through slidebox+other corpses, but not bsp/bbox/triggers
#define SOLID_EXT_BSPTRIGGER	22

// edict->deadflag values
#define	DEAD_NO					0
#define	DEAD_DYING				1
#define	DEAD_DEAD				2

#define	DAMAGE_NO				0
#define	DAMAGE_YES				1
#define	DAMAGE_AIM				2

// edict->flags
#define	FL_FLY					1
#define	FL_SWIM					2
//#define	FL_GLIMPSE				4
#define	FL_CONVEYOR				4
#define	FL_CLIENT				8
#define	FL_INWATER				16
#define	FL_MONSTER				32
#define	FL_GODMODE				64
#define	FL_NOTARGET				128
#define	FL_ITEM					256
#define	FL_ONGROUND				512
#define	FL_PARTIALGROUND		1024	// not all corners are valid
#define	FL_WATERJUMP			2048	// player jumping out of water
#define	FL_JUMPRELEASED			4096	// for jump debouncing
#define	FL_MOVECHAIN_ANGLE		(1<<15)

static inline void SV_PushCache_RefreshEdict (const edict_t *ent)
{
	qcvm_t	*vm = qcvm;
	ptrdiff_t ofs;
	int		e, slot;
	pushcache_entry_t *c;

	if (!vm || !vm->pushcache_valid || !ent)
		return;
	ofs = (const byte *)ent - (const byte *)vm->edicts;
	if (ofs <= 0)
		return;
	e = (int)(ofs / vm->edict_size);
	if (e <= 0 || e >= vm->pushcache_map_edicts)
		return;
	slot = vm->pushcache_map[e];
	if (slot < 0)
		return;
	c = &vm->pushcache[slot];
	c->groundentity = ((int)ent->v.flags & FL_ONGROUND) ? ent->v.groundentity : -1;
	VectorCopy (ent->v.absmin, c->absmin);
	VectorCopy (ent->v.absmax, c->absmax);
}

#define	SPAWNFLAG_NOT_EASY			256
#define	SPAWNFLAG_NOT_MEDIUM		512
#define	SPAWNFLAG_NOT_HARD			1024
#define	SPAWNFLAG_NOT_DEATHMATCH	2048

#define	MSG_BROADCAST		0	// unreliable to all
#define	MSG_ONE				1	// reliable to one (msg_entity)
#define	MSG_ALL				2	// reliable to all
#define	MSG_INIT			3	// write to the init string
#define	MSG_EXT_MULTICAST	4	// temporary buffer that can be splurged more reliably / with more control.
#define	MSG_EXT_ENTITY		5	// for csqc networking. we don't actually support this. I'm just defining it for completeness.

#define PVSF_NORMALPVS		0x0
#define PVSF_NOTRACECHECK	0x1
#define PVSF_USEPHS			0x2
#define PVSF_IGNOREPVS		0x3
#define PVSF_MODE_MASK		0x3
#define PVSF_NOREMOVE		0x80

// .viewpvsflags on a client edict (QSSM_SV_VIEWPVSFLAGS): what the server lets
// that client see past the map's player visibility, e.g. for observers.
#define VIEWPVS_WATER		0x1		// see entities through water
#define VIEWPVS_SLIME		0x2
#define VIEWPVS_LAVA		0x4
#define VIEWPVS_TELE		0x8
#define VIEWPVS_LIQUIDS		(VIEWPVS_WATER|VIEWPVS_SLIME|VIEWPVS_LAVA|VIEWPVS_TELE)
#define VIEWPVS_IGNOREPVS	0x10	// send every entity regardless of visibility
#define VIEWPVS_ALL			(VIEWPVS_LIQUIDS|VIEWPVS_IGNOREPVS)
byte *SV_ClientViewPVS (struct client_s *client, struct qmodel_s *worldmodel);

//============================================================================

extern	cvar_t	teamplay;
extern	cvar_t	skill;
extern	cvar_t	deathmatch;
extern	cvar_t	coop;
extern	cvar_t	fraglimit;
extern	cvar_t	timelimit;
extern	cvar_t	sv_antilag;
extern	cvar_t	sv_antilag_frac;
extern	cvar_t	sv_antilag_maxrewind;
extern	cvar_t	sv_minping;

extern	server_static_t	svs;				// persistant server info
extern	server_t		sv;					// local server

extern	client_t	*host_client;

extern	double		host_time;  // woods #smoothcam

extern	edict_t		*sv_player;

void Host_GiveInfiniteAmmoRefill (client_t *client, edict_t *ent);

//===========================================================

void SV_Init (void);

void SV_StartParticle (vec3_t org, vec3_t dir, int color, int count);
void SV_StartSound (edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation);
void SV_StartSound2 (edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation, float speed, int flags, float timeoffset);
void SV_LocalSound (client_t *client, const char *sample); // for 2021 rerelease

void SV_DropClient (qboolean crash);

void SVFTE_Ack(client_t *client, int sequence);
float SV_AntilagMaxRewind(void);
float SV_AntilagFrac(void);
void SV_AntilagInvalidatePlayer(edict_t *ent);
void SV_AntilagTrackPlayerLifetimes(void);
void SVFTE_DestroyFrames(client_t *client);
void SV_BuildEntityState(client_t *client, edict_t *ent, entity_state_t *state);
void SV_ClearClientSignonMessages(client_t *client);
qboolean SV_IsLocalClient(const client_t *client);
qboolean SV_ClientHasPendingReliable(client_t *client);
int SV_SendClientReliable(client_t *client, qboolean *completed_signon);
void SV_SendClientMessages (void);
void SV_SendSignonMessages (void);
qboolean SV_HasSpawnedClients (void);
qboolean SV_HasSigningOnClients (void);
qboolean SV_NeedsDedicatedFastIO (void);
qboolean SV_NeedsSignonPump (void);
void SV_ClearDatagram (void);
void SV_ReserveSignonSpace (int numbytes);

int SV_ModelIndex (const char *name);

void SV_SetIdealPitch (void);

void SV_AddUpdates (void);

void SV_ClientThink (void);
void SV_AddClientToServer (struct qsocket_s	*ret);

void SV_ClientPrintf (const char *fmt, ...) FUNC_PRINTF(1,2);
void SV_BroadcastPrintf (const char *fmt, ...) FUNC_PRINTF(1,2);

qboolean SV_PushDisplacement(edict_t *pusher, vec3_t move, vec3_t amove);
void SV_Physics (double frametime);
void SV_RunPlayerPostThink (client_t *client);

qboolean SV_CheckBottom (edict_t *ent);
qboolean SV_CheckWater (edict_t *ent);
qboolean SV_movestep (edict_t *ent, vec3_t move, qboolean relink);

void SV_WriteClientdataToMessage (client_t *client, sizebuf_t *msg);

void SV_MoveToGoal (void);

void SV_ConnectClient (int clientnum);	//called from the netcode to add new clients. also called from pr_ext to spawn new botclients.
void SV_CheckForNewClients (void);
void SV_RunClients (void);
void SV_RunClientMessages (void);
void SV_RunSignonClientMessages (void);
void SV_MinPing_Init (void);
void SV_MinPing_Update (client_t *cl, double ping);
void SV_MinPing_Reset (client_t *cl);
void SV_MinPing_ResetAll (void);
void SV_MinPing_Frame (void);
void SV_SaveSpawnparms ();
void SV_SpawnServer (const char *server);

void SV_SetupSkyRoom(char *value);
void SV_ReapplyPreferredNames(client_t *skip); // woods #dupnames

void SV_CheckDuplicateNames(client_t* client); // woods #dupnames

void SV_ProcessTimerExecution(void); // woods #svtimer
void SV_CleanupTimer(void); // woods #svtimer

#endif	/* _QUAKE_SERVER_H */

