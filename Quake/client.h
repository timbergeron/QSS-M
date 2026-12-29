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

#ifndef _CLIENT_H_
#define _CLIENT_H_

// client.h

typedef struct
{
	int		length;
	char	map[MAX_STYLESTRING];
	char	average; //johnfitz
	char	peak; //johnfitz
} lightstyle_t;

typedef struct // woods #teaminfo
{
	vec3_t origin;
	float time;
	float health;
	float armor;
	int items;
	double quad_time;
	double pent_time;
	double ring_time;
	vec3_t last_origin;
	float last_loc_update;
	float speed;
} teaminfo_t;

typedef struct
{
	char	name[MAX_SCOREBOARDNAME];
	float	entertime;
	int		frags;
	plcolour_t shirt;
	plcolour_t pants;
	int		ping;
	int		packetloss;
	int		movementloss;
	int		addr;			// JPG - added this // woods for #iplog
	int		spectator;	//support for fte's hybrid servers.
						//FIXME: handle quakeworld's teams.
						//FIXME: handle quakeworld's skins (QWTF may require it).
	teaminfo_t tinfo; // woods #teaminfo
	char	userinfo[8192];
} scoreboard_t;

// JPG - added this for teamscore status bar and proquake messages // rook / woods 8/31/2021 #pqteam
typedef struct
{
	int colors;
	int frags;
} teamscore_t;

typedef struct
{
	int		destcolor[3];
	float	percent;		// 0-256 -- woods iw
} cshift_t;

extern cshift_t		cshift_empty; // woods (iw) #democontrols
extern cshift_t		cshift_water, cshift_slime, cshift_lava; // woods #cshiftwater

#define	CSHIFT_CONTENTS	0
#define	CSHIFT_DAMAGE	1
#define	CSHIFT_BONUS	2
#define	CSHIFT_POWERUP	3
#define CSHIFT_DEAD     4 // woods #cdead
#define	NUM_CSHIFTS		5 // woods #cdead

#define	NAME_LENGTH	64


//
// client_state_t should hold all pieces of the client state
//

#define	SIGNONS		4			// signon messages to receive before connected

#define	MAX_DLIGHTS		64 //johnfitz -- was 32
typedef struct
{
	vec3_t	origin;
	float	radius;
	float	spawn;				// woods (iw) #democontrols
	double	die;				// stop lighting after this time
	float	decay;				// drop this each second
	float	minlight;			// don't add when contributing less
	int		key;
	int		style;				// lightstyle index, or -1 for unstyled
	vec3_t	channelfade;		// scripted particle light RGB fade per second
	vec3_t	color;				//johnfitz -- lit support via lordhavoc
	qboolean csqc_owned;	// QC-created lights remain queryable by restricted HUDs
	float	map_intensity;		// positive for rerelease dynamiclight entities
	vec3_t	cone_dir;
	float	cone_cos;			// <= -1 for an omnidirectional map light
} dlight_t;


#define	MAX_BEAMS	128 //johnfitz -- was 24 // woods -- was 32
typedef struct
{
	int		entity;
	struct qmodel_s	*model;
	qboolean	lightning; // woods #beamspoly
	float	starttime; // woods (iw) #democontrols
	float	endtime;
	vec3_t	start, end;
	const char *trailname;
	struct trailstate_s *trailstate;
} beam_t;

qboolean CL_BeamTrailIsLightning(const char *trailname); // woods #beamspoly
void CL_Beam_CalculatePositions(const beam_t *b, vec3_t start, vec3_t end); // woods #beamspoly

#define	MAX_MAPSTRING	2048
#define	MAX_DEMOS		8
#define	MAX_DEMONAME	16

typedef enum {
ca_dedicated, 		// a dedicated server with no ability to start a client
ca_disconnected, 	// full screen console with no connection
ca_connected		// valid netcon, talking to a server
} cactive_t;

typedef enum {
	DLB_MISSING,
	DLB_PENDING
} dlblock_state_t;

typedef struct dlblock_s
{
	unsigned int start;
	unsigned int end;
	dlblock_state_t state;
	double requesttime;
	unsigned int requests;	//exclude retransmitted chunks from RTT samples.
	unsigned int requestseq;	//per-file send order for guarded fast retransmit.
	unsigned int later_acks;	//distinct later-requested replies received while pending.
	struct dlblock_s *next;
} dlblock_t;

//
// the client_static_t structure is persistant through an arbitrary number
// of server connections
//
typedef struct
{
	cactive_t	state;

// personalization data sent to server
	char		spawnparms[MAX_MAPSTRING];	// to restart a level

// demo loop control
	int		demonum;		// -1 = don't play demos
	char		demos[MAX_DEMOS][MAX_DEMONAME];	// when not playing

// demo recording info must be here, because record is started before
// entering a map (and clearing client_state_t)
	qboolean	demorecording;
	qboolean	demoplayback;
	qboolean	demoreelplayback;
	qboolean	demo_had_overtime;
	int		demo_marker_count;
	int		demo_record_frame_count;

	// woods #demopercent (Baker Fitzquake Mark V)

	int			demo_file_length;		// Length of file in bytes
	int			demo_offset_start;		// If in a pak, the offset into the file otherwise 0.
	int			demo_offset_current;	// Current offset into the file, updated as the demo is player

	float		demo_hosttime_start;	// For measuring capturedemo time completion estimates.
	float		demo_hosttime_elapsed;	// Does not advance if paused.
	float		demo_cltime_start;		// Above except cl.time
	float		demo_cltime_elapsed;	// Above except cl.time

	char		demoname[MAX_OSPATH];	// So we can print demo whatever completed. 

	// end woods #demopercent ((Baker Fitzquake Mark V)

// did the user pause demo playback? (separate from cl.paused because we don't
// want a svc_setpause inside the demo to actually pause demo playback).
	qboolean	demopaused;

	// demo playback speed (<0 = rewinding; 0 = paused; >0 = forward) // woods (iw) #democontrols
	float	demospeed;

	// base demo speed; different from demospeed when fast-forwarding/rewinding or when playback is paused
	// (we want to be able to set playback speed to 1/2x, pause, and then resume playback at 1/2x not 1x)
	float		basedemospeed;

	qboolean	timedemo;
	int		forcetrack;		// -1 = use normal cd track
	char		demofilename[MAX_OSPATH]; // woods (iw) #democontrols
	FILE		*demofile; // recording
	fshandle_t	demo_read;
	long		demofilestart;	// for demos in pak files // woods (iw) #democontrols
	long		demofilesize; // woods (iw) #democontrols
	int		td_lastframe;		// to meter out one message a frame
	int		td_startframe;		// host_framecount at start
	float		td_starttime;		// realtime at second frame of timedemo

// connection information
	int		signon;			// 0 to SIGNONS
	struct qsocket_s	*netcon;
	sizebuf_t	message;		// writing buffer to send to server

//downloads don't restart/fail when the server sends random serverinfo packets
	struct
	{
		qboolean active;
		unsigned int size;
		FILE	*file;
		qboolean chunked;
		unsigned int completedbytes;
		unsigned int ratebytes;
		int		rate;
		double	ratetime;
		double	chunkedstaleuntil;
		double	chunkrtt;
		double	chunkrttvar;
		double	chunkrttmin;	//RTT estimates persist across files until disconnect.
		double	chunkrttmin_time;
		qboolean chunkreliable;	//connection fallback for peers rejecting unreliable nextdl.
		qboolean chunkunreliable_ok;	//credited data proves the request path works on this connection.
		double	chunkprogress_time;
		double	chunkwindow;
		double	chunkthreshold;
		double	chunkcredit;
		double	chunkcredit_time;
		double	chunkloss_time;
		unsigned int chunkrequestseq;
		qboolean chunksequence_valid;
		unsigned int chunksequence;	//reject old-file datagrams after a reliable start marker.
		dlblock_t *dlblocks;
		char	current[MAX_QPATH];	//also prevents us from repeatedly trying to download the same file
		char	temp[MAX_OSPATH];		//the temp filename for the download, will be renamed to current
		char	savename[MAX_QPATH];	//csprogs.dat only: hash-named destination (csprogsvers/<hash>.dat) instead of current
		float	starttime;
		float	percent;		// -1 if unknown, otherwise 0-100
		double	received;
		double	total;
	} download;

	char userinfo[8192];
//Spike -- menuqc stuff.
	qcvm_t menu_qcvm;

	unsigned	map_crc_quick_server; // woods #mapcrc - quick CRC advertised by server
	unsigned	map_crc_full_server; // woods #mapcrc - full CRC advertised by server

	double	netdrops_request_time; // woods - realtime a forwarded netdrops was sent; 0 = none pending
} client_static_t;

extern client_static_t	cls;

//
// the client_state_t structure is wiped completely at every
// server signon
//
typedef struct
{
	int			movemessages;	// since connecting to this server
								// throw out the first couple, so the player
								// doesn't accidentally do something the
								// first frame
	int			ackedmovemessages;	// echo of movemessages from the server.
	usercmd_t	movecmds[128];	// ringbuffer of previous movement commands (journal for prediction)
#define MOVECMDS_MASK (countof(cl.movecmds)-1)
	usercmd_t	pendingcmd;		// accumulated state from mice+joysticks.
	vec3_t		accummoves;		//mostly to accumulate mouse movement for mouse-strafe
	float		lastcmdtime;	//should use movecmds... mneh, might be uninitialised.

// information for local display
	int			stats[MAX_CL_STATS];	// health, etc
	float		statsf[MAX_CL_STATS];
	char		*statss[MAX_CL_STATS];
	int			items;			// inventory bit flags
	float	item_gettime[32];	// cl.time of aquiring item, for blinking
	float		faceanimtime;	// use anim frame if cl.time < this

	cshift_t	cshifts[NUM_CSHIFTS];	// color shifts for damage, powerups
	cshift_t	prev_cshifts[NUM_CSHIFTS];	// and content types

// the client maintains its own idea of view angles, which are
// sent to the server each frame.  The server sets punchangle when
// the view is temporarliy offset, and an angle reset commands at the start
// of each level and after teleporting.
	vec3_t		mviewangles[2];	// during demo playback viewangles is lerped
								// between these
	double		last_angle_time;		// JPG - autodetects continuous svc_setangles (from Proquake)   // woods #smoothcam
	double		last_setangle_mtime;	// mtime[0] of the latest snapshot that carried an svc_setangle // woods #smoothcam
	struct {								// woods #smoothcam -- recent setangle samples for cubic interpolation
		double	time;						// snapshot time (cl.mtime[0] when the setangle arrived)
		vec3_t	angles;
	}			setangle_hist[3];
	int			setangle_hist_count;		// woods #smoothcam
	struct {								// woods #smoothcam -- cl_smoothcam_cubic 2 filter state
		qboolean	active;					// lerpangles holds a filtered angle this frame
		int			viewentity;				// player being watched
		unsigned int snaps;					// view_snaps when last run
		qboolean	jumped;					// an angle since the last run was a jump, not a turn
		double		hold_mtime;				// don't lerp within this snapshot, its angles are a jump
		qboolean	settling;				// new player, but maybe still the old one's angles
		double		settle_mtime;			// last_setangle_mtime when settling began
		vec3_t		pos[2];					// the two lowpass stages
	}			smoothcam;
	vec3_t		viewangles;

	vec3_t		mvelocity[2];	// update by server, used for lean+bob
								// (0 is newest)
	vec3_t		velocity;		// lerped between mvelocity[0] and [1]

	vec3_t		punchangle;		// temporary offset

// pitch drifting vars
	float		pitchvel;
	qboolean	nodrift;
	float		driftmove;
	double		laststop;
	double		lastcenterstart;

	float		crouch;			// local amount for smoothing stepups

	qboolean	paused;			// send over by server
	qboolean	onground;
	qboolean	inwater;
	qboolean	forceunderwater;	// QuakeC liquid brushes can submerge the player in an empty leaf.

	int			intermission;	// don't change view angle, full screen, etc
	int			completed_time;	// latched at intermission start

	double		mtime[2];		// the timestamp of last two messages
	double		time;			// clients view of time, should be between
								// servertime and oldservertime to generate
								// a lerp point for other data
	double		oldtime;		// previous cl.time, time-oldtime is used
								// to decay light values and smooth step ups


	float		last_received_message;	// (realtime) for net trouble icon
	float		spawntime;		// time when signon 4 was received

//
// information that is static for the entire time connected to a server
//
	struct qmodel_s		*model_precache[MAX_MODELS];
	struct qmodel_s		*model_precache_csqc[MAX_MODELS];
	struct sfx_s		*sound_precache[MAX_SOUNDS];

	char		mapname[128];
	char		levelname[128];	// for display on solo scoreboard //johnfitz -- was 40.
	int			viewentity;		// cl_entitites[cl.viewentity] = player
	int			maxclients;
	int			gametype;

// refresh related state
	struct qmodel_s	*worldmodel;	// cl_entitites[0].model
	struct efrag_s	*free_efrags;
	int			num_efrags;
//	int			num_entities;	// held in cl_entities array
//	int			num_statics;	// held in cl_staticentities array
	entity_t	viewent;			// the gun model

	entity_t	*entities;	//spike -- moved into here
	int			max_edicts;
	int			num_entities;
	int			*active_entities;
	int			max_active_entities;
	int			num_active_entities;
	qboolean	active_entities_valid;

	struct cl_static_entities_s
	{
		entity_t		*ent;
		unsigned int	num_clusters;
		int				clusternums[MAX_ENT_LEAFS];
		vec3_t			absmin, absmax;
	} *static_entities; //spike -- was static
	int			max_static_entities;
	int			num_statics;
	qboolean	light_candles_initialized;

	int			cdtrack, looptrack;	// cd audio

// frag scoreboard
	scoreboard_t	*scores;		// [cl.maxclients]

	unsigned	protocol; //johnfitz
	unsigned	protocolflags;
	unsigned	protocol_pext1;	//spike -- flag of fte protocol extensions
	unsigned	protocol_pext2;	//spike -- flag of fte protocol extensions
	qboolean	protocol_dpdownload;
	qboolean	wronggamedir;	//blocks downloads
	char		server_gamedir[MAX_OSPATH];
	qboolean	wronggamedir_latewarned;
	qboolean	suppress_precache_miss_warnings;
	int		suppressed_model_precache_warnings;
	int		suppressed_sound_precache_warnings;

#ifdef PSET_SCRIPT
	qboolean	protocol_particles;
	struct
	{
		const char *name;
		int index;
	} particle_precache[MAX_PARTICLETYPES];
	struct
	{
		const char *name;
		int index;
	} local_particle_precache[MAX_PARTICLETYPES];
#endif
	int ackframes[8];	//big enough to cover burst
	unsigned int ackframes_count;
	qboolean requestresend;

	char stuffcmdbuf[1024];	//comment-extensions are a thing with certain servers, make sure we can handle them properly without further hacks/breakages. there's also some server->client only console commands that we might as well try to handle a bit better, like reconnect
	char printbuffer[1024];
	enum
	{
		PRINT_NONE,
		PRINT_PINGS,
//		PRINT_STATUSINFO,
//		PRINT_STATUSPLAYER,
//		PRINT_STATUSIP,
	} printtype;
	int printplayer;
	float expectingpingtimes;
	int pings_requested;
	qboolean pingplreport_received;
	qboolean pings_unsupported;
	float expectingpltimes;  // woods #scrpl
	float printversionresponse;
	float printqsys; // woods #q_sysinfo (qrack)
	struct
	{
		qboolean pending, probing;
		double expires;
		char system[256], display[256]; // held so every line goes out in one packet
		char keyboard[256], mouse[256], audio[81];
	} sysinfo_reply;
	float printconfig; // woods #f_config
	float printrandom; // woods #f_random
	float printmodifiedresponse;

	//spike -- moved this stuff here to deal with downloading content named by the server
	qboolean sendprespawn;	//download+load content, send the prespawn command once done
	int		model_count;
	int		model_download;
	char	model_name[MAX_MODELS][MAX_QPATH];
	char	model_name_csqc[MAX_MODELS][MAX_QPATH];	//negative indexes in the csqc are csqc ones.
	int		sound_count;
	int		sound_download;
	char	sound_name[MAX_SOUNDS][MAX_QPATH];
	int		loc_download; // woods #locdownloads
	int		skybox_download; // woods #skydownloads
	int		csprogs_download;	// 0 until the csprogs.dat stage has run for this map
	//spike -- end downloads

	qcvm_t	qcvm;	//for csqc.
	float	csqc_sensitivity;	//scaler for sensitivity
	size_t	ssqc_to_csqc_max;
	edict_t **ssqc_to_csqc;		//to find the csqc ent for an ssqc index.

	float		zoom; // woods #zoom (ironwail)
	float		zoomdir; // woods #zoom (ironwail)

	qboolean	listener_defined;
	vec3_t		listener_origin;
	vec3_t		listener_axis[3];

	char serverinfo[8192];	// \key\value infostring data.
	unsigned int crmod_vote_slots;
	double crmod_vote_until;

	teamscore_t*	teamscores;			// [13] - JPG for teamscores in status bar // woods #pqteam                  
	qboolean		teamgame;			// JPG = true for match, false for individual // woods #pqteam
	int				minutes;			// JPG - for match time in status bar // woods #pqteam
	int				seconds;			// JPG - for match time in status bar // woods #pqteam
	double			last_match_time;	// JPG - last time match time was obtained // woods #pqteam
	double			match_elapsed_time;	// elapsed match seconds at the last timer update
	double			match_elapsed_last_update_time;
	int				match_elapsed_last_remaining;
	int				match_elapsed_match_length;
	int				match_elapsed_seed_samples;
	qboolean		match_elapsed_overtime_seen;
	qboolean		match_elapsed_valid;
	qboolean		stat_time_from_server;
	qboolean		stat_matchstarttime_from_server;
	double			last_ping_time;		// JPG - last time pings were obtained // woods #pqteam
	qboolean		console_ping;		// JPG 1.05 - true if the ping came from the console // woods #pqteam
	double			last_status_time;	// JPG 1.05 - last time status was obtained // woods #pqteam
	qboolean		console_status;		// JPG 1.05 - true if the status came from the console // woods #pqteam
	double			match_pause_time;	// JPG - time that match was paused (or 0) // woods #pqteam
	vec3_t			death_location;		// JPG 3.20 - used for %d formatting #loc // woods #pqteam

	int			conflag;			// woods for keeping track of what's coming in string for parsing #confilter #ghostcode
	int			packetloss;			// woods for keeping track of what's coming in string for parsing #scrpl
	int			pltotal;			// woods for keeping track of what's coming in string for parsing #scrpl
	char		flagstatus[2];		// woods for #flagstatus
	char		ghostcode[4];		// woods for ghost code to memory #ghostcode
	char		observer[2];		// woods for ghost code to memory #observer
	int			server;				// woods for server type detection #servertype
	int			fps;				// woods #f_config
	int			modtype;			// woods #modtype detect mp server mod type 6 - runequake, 5 - FTE, 4 - hybrid crx, 3 - crmod, 2 - crctf, 1 - crx
	int			modetype;			// woods crx mode detection -- 1 - ctf, 2 - dm, 3 - ra, 4 - ca, 5 - airshot, 6 - wipeout, 7 - freetag
	int			playmode;			// woods crx play mode detection -- 1 - match, 2 - ffa/normal/pug, 3 - practice
	int			teamscore[3];		// woods #hud_diff	
	int			teamcolor[3];		// woods #hud_diff
	int			realviewentity;		// woods #hud_diff
	int			playerentity;		// woods #playerbadge first svc_setview after serverinfo: our own slot, whatever camera the mod picks later
	int			matchinp;
	int			notobserver;		// woods tool for detecting match participation
	qboolean	eyecam;
	int			demo_eyecam_target;	// woods #demoeyecam - entity number of detected chasecam target
	char		lastchat[256];		// woods #like
	vec3_t		lerpangles;			// JPG - angles now used by view.c so that smooth chasecam doesn't fuck up demos // woods #smoothcam
	int			fullpitch;			// woods #pqfullpitch

	struct itemtimer_s // woods #obstimers (FTE)
	{
		double end;
		int entnum;
		char *timername;
		double start;
		float duration;
		vec3_t origin;
		vec3_t rgb;
		float radius;
		int modelindex, skinnum; // item skin retained while the pickup is hidden
		qboolean model_resolved;
		struct itemtimer_decal_s *decal;
		double last_update;
		qboolean was_paused;
		int holder;			// mega: scoreboard index + 1 while held, -1 once released
		float holder_peak;	// mega: holder's highest health seen while held
		float held_fraction;	// mega: remaining rot (0..1), or 0 when not held
		struct itemtimer_s* next;
	} *itemtimers;

} client_state_t;


//
// cvars
//
extern	cvar_t	cl_name;
extern	cvar_t	cl_topcolor, cl_bottomcolor;

extern	cvar_t	cl_upspeed;
extern	cvar_t	cl_forwardspeed;
extern	cvar_t	cl_backspeed;
extern	cvar_t	cl_sidespeed;
extern	cvar_t	cl_noclip_speed;

extern	cvar_t	cl_movespeedkey;

extern	cvar_t	cl_yawspeed;
extern	cvar_t	cl_pitchspeed;

extern	cvar_t	cl_anglespeedkey;

extern	cvar_t	cl_alwaysrun; // QuakeSpasm

extern	cvar_t	cl_autofire;

extern	cvar_t	cl_recordingdemo;
extern	cvar_t	cl_demo_format;
extern	cvar_t	cl_demo_minframes;
extern	cvar_t	cl_shownet;
extern	cvar_t	cl_nolerp;
extern	cvar_t	cl_demoreel;
extern	cvar_t	cl_confirmquit;
extern	cvar_t	cl_demoreel_playback_controls;
extern	cvar_t	cl_demoeyes;
extern	cvar_t	cl_ctf_pub_modelswap;

extern	cvar_t	cfg_unbindall;
extern	cvar_t	cfg_save_aliases; // woods #serveralias

extern	cvar_t	cl_pitchdriftspeed;
extern	cvar_t	lookspring;
extern	cvar_t	lookstrafe;
extern	cvar_t	sensitivity;

extern	cvar_t	m_pitch;
extern	cvar_t	m_yaw;
extern	cvar_t	m_forward;
extern	cvar_t	m_side;

extern	cvar_t	cl_beams_polygons; // woods #beamspoly
extern	cvar_t	cl_truelightning; // woods for truelightning #truelight
extern	cvar_t	cl_lightning_zadjust; // woods for truelightning #truelight
extern	cvar_t	gl_lightning_alpha; // woods transparent lightning #lightalpha
extern	cvar_t	cl_chatmode; // woods #ezsay
extern	cvar_t	cl_afk; // woods #smartafk
extern  cvar_t	cl_idle;  // woods #damage
extern  cvar_t	cl_idledisconnect; // #idledisconnect
void CL_NoteUserInput (void);
double CL_LastUserInputTime (void);
qboolean CL_IdleDisconnectPending (void);
void CL_IdleDisconnect_Frame (void);
extern  cvar_t	cl_smartspawn; // woods #spawntrainer
extern  cvar_t	r_explosionlight; // woods #explosionlight
extern  cvar_t	cl_autovote; // woods #autovote
extern  cvar_t	cl_autovote_list; // woods #autovote
extern	cvar_t	cl_contentfilter; // woods #contentfilter

#define	MAX_TEMP_ENTITIES			1024		//johnfitz -- was 64 // woods -- was 256

extern	client_state_t	cl;

// FIXME, allocate dynamically
extern	lightstyle_t	cl_lightstyle[MAX_LIGHTSTYLES];
extern	dlight_t		cl_dlights[MAX_DLIGHTS];
extern	entity_t		cl_temp_entities[MAX_TEMP_ENTITIES];
extern	beam_t			cl_beams[MAX_BEAMS];
extern	entity_t		**cl_visedicts;
extern	int				cl_numvisedicts;
extern	int				cl_maxvisedicts;	//extended if we exceeded it the previous frame

//=============================================================================

//
// cl_main
//
dlight_t *CL_AllocDlight (int key);
dlight_t *CL_AllocStaticDlight (void);
float CL_ViewCrouch(const vec3_t origin, qboolean onground, qboolean csqc);
void	CL_DecayLights (void);

void CL_Init (void);
qboolean CL_ViewingQ3ItemBobbingItem (void);

void CL_EstablishConnection (const char *host);
void CL_ResetCSProgsDownload (void);

/* What happened to this map's CSQC, filled by the csprogs download stage and
 * CL_LoadCSProgs; read by the connect line and cl_status. */
typedef struct
{
	char		download[128];	// download stage outcome
	char		state[128];		// "full", "limited (...)" or why nothing loaded
	char		file[MAX_QPATH];	// module that loaded
	unsigned int	size, hash;		// of the loaded module
	qboolean	loaded;
	qboolean	announce;		// print the load line once prespawn is queued
} csqc_status_t;
extern csqc_status_t cl_csqcstatus;
qboolean CL_BeginConnect (const char *host);
void CL_ConnectFrame (void);
qboolean CL_CancelConnect (void);
qboolean CL_CancelPortPingProbe (void);
void CL_MarkNextConnectFromMenu (void);
qboolean CL_ConsumeNextConnectFromMenu (void);
void CL_Signon1 (void);
void CL_Signon2 (void);
void CL_Signon3 (void);
void CL_Signon4 (void);

void CL_Disconnect (void);
void CL_Disconnect_f (void);
void CL_NextDemo (void);
void CL_PlayDemo (const char *name, qboolean demoreelplayback);

void SV_SanitizeNameChars(char *name);
void SV_UpdateInfo(int edict, const char *keyname, const char *value);

//
// cl_input
//
typedef struct
{
	int		down[2];		// key nums holding it down
	int		state;			// low bit is down state
	double	downtime;		// when KeyDown() last time called for that button -- woods #idrive
	double	uptime;			// when KeyUp() last time called for that button -- woods #idrive
	uint64_t downseq;		// monotonic press order for same-frame cl_iDrive tie-breaking
} kbutton_t;

extern	kbutton_t	in_mlook, in_klook;
extern 	kbutton_t 	in_strafe;
extern 	kbutton_t 	in_speed;
extern	kbutton_t	in_attack; // JPG - added this for completeness from PROQUAKE  // woods #smoothcam

void CL_InitInput (void);
void CL_AccumulateCmd (void);

// weapon wheel (cl_input.c)
void	Wheel_Init (void);
void	Wheel_Reset (void);
qboolean Wheel_IsOpen (void);
void	Wheel_UpdateSelection (float stick_x, float stick_y);
void	Wheel_UpdateMouse (float dx, float dy);
void	Wheel_ScrollSelection (int direction);
void	Wheel_Cancel (void);
void	Wheel_ClearIcons (void);
qboolean Wheel_BlockBButton (void);
void	Wheel_BlockBButtonRelease (void);
void	Wheel_ClearBBlock (void);
const char *Wheel_MenuWeaponName (int weapon_index);
qboolean Wheel_MenuWeaponAvailable (int weapon_index);
void	Wheel_MenuBuildOrder (int *visible, int *visible_count, int *hidden, int *hidden_count, int max_count);
void	Wheel_MenuSetOrder (const int *visible, int visible_count);
void	Wheel_MenuResetOrder (void);
int		Wheel_MenuPreviewStart (void);
int		Wheel_MenuPreviewScroll (int pick, int direction);
int		Wheel_MenuPreviewPickFromPoint (int pick, float x, float y);
void	Wheel_MenuDrawPreview (int pick);
void	Wheel_Draw (void);
void	Wheel_ShutdownGL (void);	// invalidate cached GLSL program on context loss

void CL_SendCmd (void);
void CL_SendMove (const usercmd_t *cmd);
void CL_SendLagMove (void); // JPG - synthetic lag // woods #pqlag
qboolean CL_HasQueuedLagMoves (void); // woods #pqlag
double CL_NextLagMoveTime (void); // woods #pqlag -- Sys_DoubleTime deadline of oldest queued move, or -1
double CL_GetActiveLagDelay (void); // woods #pqlag -- current synthetic outgoing delay in seconds
void CL_FlushLagMoves (void); // woods #pqlag -- send everything still queued (lag switched off)
void CL_ClearLagMoves (void); // woods #pqlag -- discard stale queued moves (map change)
void CL_ResetLagMoves (void); // woods #pqlag -- discard queue & announcement state (disconnect)
void CL_AnnouncePQLagOnSpawn (void); // woods #pqlag -- announce carried-over lag once spawned
void CL_TargetPing_NoteCmdAck (int seq, double wall_now); // woods #pqlag -- PEXT2/DP7 natural RTT tracking for cl_ping
void CL_TargetPing_NoteServerTime (double svtime); // woods #pqlag -- server tickrate estimate for cl_ping
void CL_TargetPing_NoteServerPing (int slot, int ping_ms); // woods #pqlag -- scoreboard bias trim & classic NQ fallback
int  CL_ReadFromServer (void);
void CL_AdvanceClientTime (qboolean update_oldtime);
int  CL_ReadFromServerPackets (qboolean advance_time, qboolean update_oldtime);
int  CL_FinishReadFromServer (void);
void CL_FlushReliable (void);
void CL_NoteServerSnapshot (double svtime, double wall_now);
void CL_LowLatency_f (cvar_t *var);
void CL_NoteCmdSent (int seq, double wall_now);
void CL_NoteCmdAck (int seq, double wall_now);
double CL_ComputeSendPhaseCorrection (double send_wall, double net_interval);
void CL_RefreshLiveLerpAngles (void);
void CL_SmoothcamCheckJump (void); // woods #smoothcam
void CL_SysinfoFrame (void);
qboolean CL_InCutscene (void);
void CL_AdjustAngles (void);
void CL_BaseMove (usercmd_t *cmd, qboolean isfinal);
void CL_FinishMove(usercmd_t *cmd, qboolean isfinal);

void CL_Download_Data(void);
void CL_Download_Chunked(void);
qboolean CL_Download_ShouldParseChunked(void);
qboolean CL_CheckDownloads(void);
qboolean CL_CopyFromOtherGameDir(const char *relpath); // woods #siblingcopy
void CL_InitWebDownloads(qboolean run_checks);
qboolean CL_CancelActiveDownload(void);
void CL_AsyncDownload_Cancel(void);
void CL_AsyncDownload_Frame(void);
void CL_AsyncDownload_Shutdown(void);
void CL_LocDownload_Frame(void);
void CL_LocDownload_Cancel(void);
qboolean CL_AsyncDownload_StartSkybox(const char *filename, const char *url,
	web_download_result_t *result_out);
void CL_WebDownloadChecks_Abort(void);	// flag in-flight startup probes to abort; call early in quit so the join in shutdown doesn't wait on them
qboolean CL_ModDownloadRepo(char *out, size_t outsize);
qboolean CL_ModDownloadsAvailable(void);
qboolean CL_DownloadRepoIsQ1Tools(void);
qboolean CL_GithubReleasesUrls(const char *repopath, char *api_url, size_t api_sz, char *asset_prefix, size_t prefix_sz);
qboolean CL_GithubRawPrefix(const char *repopath, char *out, size_t outsize);
qboolean CL_GithubRawFileUrl(const char *repopath, const char *subpath, char *out, size_t outsize);
qboolean CL_QWMapListDownloadsAvailable(void);
void CL_QWMapListDownloadsRetry(void);

void CL_ParseEffect (qboolean big);
void CL_UpdateBeam (struct qmodel_s *m, const char *trailname, const char *impactname, int ent, float *start, float *end);
void CL_ParseTEnt (void);
void CL_UpdateTEnts (void);
void CL_ClearSpriteEffects (void);

#define SPRITE_EFFECT_ADDITIVE		(1u<<0)
#define SPRITE_EFFECT_TRANSLUCENT	(1u<<1)
#define SPRITE_EFFECT_FULLBRIGHT	(1u<<2)
#define SPRITE_EFFECT_NOSHADOW		(1u<<3)

void CL_SpawnSpriteEffect (vec3_t org, vec3_t dir, vec3_t orientationup, struct qmodel_s *model,
						   int startframe, int framecount, float framerate, float alpha,
						   float scale, float randspin, float gravity, int traileffect,
						   unsigned int renderflags, int skinnum, float red, float green, float blue);

void CL_FreeState(void);
void CL_ClearState (void);
void CL_ClearTrailStates(void);
void CL_ClearScoreboardPacketLoss(void);
void CL_PrintWrongGameDirWarning(void);
const char *CL_GetSafeUserinfoForClientSlot(int playernum);
const char *CL_GetSafeViewEntityUserinfo(void);
const char *CL_GetSafeRealViewEntityUserinfo(void);
void CL_UpdateEyecam (void); // woods
qboolean CL_UserinfoSpectating(const char *userinfo);
qboolean CL_ScoreIsPlaying(const scoreboard_t *score);
int CL_CountPlayers(int *others);
qboolean CL_ScoreboardNameHasReadyStatus(const char *name);
qboolean CL_LocalPlayerHasReadyStatus(void);
struct qmodel_s *CL_CTFPugTranslateModel(struct qmodel_s *model);
//like fteqw, treat an out-of-range weapon model index from the server as no view model,
//rather than indexing past the end (or before the start) of cl.model_precache.
static inline struct qmodel_s *CL_ViewWeaponModel (void)
{
	int i = cl.stats[STAT_WEAPON];
	return (i > 0 && i < MAX_MODELS) ? cl.model_precache[i] : NULL;
}
qboolean CL_CTFPugSwapMayRun(void);
qboolean CL_CTFPugSwapEntityModel(entity_t *ent);

//
// cl_demo.c
//
void CL_StopPlayback (void);
int CL_GetMessage (void);
void CL_AdvanceTime(void); // woods (iw) #democontrols
void CL_FinishDemoFrame(void); // woods (iw) #democontrols
void CL_DemoSetAngle (void); // woods
qboolean CL_DemoSeekFastPump(void); // host-frame demo seek pump (restart, rewind, forward, marker, frame, time, byte-offset)
qboolean CL_DemoSeekConsumeFrameActivity(void); // true once when current host frame did seek-speed demo parsing
qboolean CL_DemoSeekActive(void); // true while demo seek/restart warp is active; suppresses parser side effects
void CL_AddDemoRewindSound(int entnum, int channel, sfx_t* sfx, vec3_t pos, int vol, float atten); // woods (iw) #democontrols
void CL_AddDemoRewindItemTimer(int entnum, const vec3_t origin, const struct itemtimer_s *previous); // woods #obstimers -- previous is NULL for a new timer
void CL_RestoreItemTimer(int entnum, const vec3_t origin, const struct itemtimer_s *previous); // woods #obstimers -- undo one //it when a demo rewinds
void CL_AddDemoRewindTeamInfo(int slot); // woods #teaminfo -- before a //tinfo is applied
void CL_AddDemoRewindFlag(const char *key); // woods #flagstatus -- before an //svi is applied; ignores other keys
void CL_RestoreFlagState(const char *key, const char *value); // woods #flagstatus
qboolean CL_DemoScrubActive(void);
qboolean CL_DemoScrub_Begin(float pct);
void CL_DemoScrub_Update(float pct);
void CL_DemoScrub_End(float pct);
void CL_DemoScrub_Cancel(void);
qboolean CL_DemoScrub_GetDisplayPercent(float *pct);
qboolean CL_DemoScrub_GetDisplayTime(float *seconds);
qboolean CL_DemoSeekRelativeSeconds(float seconds);
qboolean CL_DemoSeekPercent(float pct);

void CL_Stop_f (void);
void CL_StopRecording (void);
void CL_Record_f (void);
void CL_Demo_Init (void);
void CL_Demo_Frame (void);
void CL_Demo_Shutdown (void);
void CL_WriteDemoVoiceMessage(byte command, byte codec_generation, byte sequence,
	const byte *data, size_t data_size);
void CL_PlayDemo_f (void);
void CL_TimeDemo_f (void);
void CL_JumpDemo_f (void);
int CL_GetDemoFrameCount(void); // woods #demoframes
int CL_GetDemoTotalFrameCount(void); // woods #demoframes
byte *CL_LoadDemoBuffer(const char *name, int *length_out);
byte *CL_LoadDemoBufferFromFile(const char *path, int *length_out);
int CL_CountDemoFramesInBufferLimit(const byte *data, int length, int limit);
int CL_CountDemoFramesInFileLimit(const char *path, int limit);
int CL_DemoMinFramesThreshold(qboolean *auto_delete);

//
// cl_parse.c
//
void CL_ParseServerMessage (void);
void CL_RegisterParticles(void);
void CL_SpawnClientLightCandles (void);
//void CL_NewTranslation (int slot);

//
// view
//
void V_StartPitchDrift (void);
void V_StopPitchDrift (void);

void V_RenderView (void);
//void V_UpdatePalette (void); //johnfitz
void V_Register (void);
void V_ParseDamage (void);
void V_SetContentsColor (int contents);

//
// cl_tent
//
void CL_InitTEnts (void);
void CL_SignonReply (void);
void CL_ConnectTimingBegin (void);
void CL_ConnectTimingMark (const char *phase);
void CL_ConnectTimingEnd (void);
float CL_TraceLine (vec3_t start, vec3_t end, vec3_t impact, vec3_t normal, int *ent);

//
// chase
//
extern	cvar_t	chase_active;
extern	cvar_t	chase_modelangles;
extern	cvar_t	cl_demo_eyecam; // woods #demoeyecam

void Chase_Init (void);
void TraceLine (vec3_t start, vec3_t end, float pushoff, vec3_t impact);
void Chase_UpdateForDrawing (void);	//johnfitz
qboolean Chase_GetPlayerModelAngleOffset (entity_t *e, vec3_t out);
#endif	/* _CLIENT_H_ */
