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
// cl_main.c  -- client main loop

#include "quakedef.h"
#include "bgmusic.h"
#include "pmove.h"
#include "net_ws.h"

#include "arch_def.h"
#ifdef PLATFORM_UNIX
//for unlink
#include <unistd.h>
#endif
#include <errno.h>
#include <string.h>

#include "net_curl.h" // woods #webdl
#include "cfgfile.h" // woods #webdl
#include "q_ctype.h" // woods #entcopy
#include <time.h>

void CL_RotateModel_OnChange(cvar_t* var); // woods #clmrotate
void CL_RotateModel_f(void); // woods #clmrotate
void CL_RotateModel_RebuildFromCvar(void); // woods #clmrotate
void CL_RotateModel_Cvar_Completion_f(cvar_t* cvar, const char* partial); // woods #clmrotate
void CL_DemoMark_f(void); // woods #demomark
static void CL_OptionalDownloadCache_ClearPending(void);
static void CL_DisconnectInternal(const char *transferhost);

// we need to declare some mouse variables here, because the menu system
// references them even when on a unix system.

// these two are not intended to be set directly
cvar_t	cl_name = {"name", "player", CVAR_ARCHIVE | CVAR_USERINFO};
cvar_t	cl_topcolor = {"topcolor", "", CVAR_ARCHIVE | CVAR_USERINFO};
cvar_t	cl_bottomcolor = {"bottomcolor", "", CVAR_ARCHIVE | CVAR_USERINFO};

cvar_t	cl_shownet = {"cl_shownet","0",CVAR_NONE};	// can be 0, 1, or 2
cvar_t	cl_nolerp = {"cl_nolerp","0",CVAR_NONE};
cvar_t	cl_smoothcam_cubic = {"cl_smoothcam_cubic","0",CVAR_ARCHIVE}; // woods #smoothcam -- observer/eyecam angles: 0 = linear, 1 = cubic, 2 = filtered eyecam (smoothest, ~40 ms behind)
cvar_t	cl_nopred = {"cl_nopred", "0", CVAR_ARCHIVE};	//name comes from quakeworld.

cvar_t	cfg_unbindall = {"cfg_unbindall", "1", CVAR_ARCHIVE};
cvar_t	cfg_save_aliases = {"cfg_save_aliases", "1", CVAR_ARCHIVE}; // woods #serveralias

cvar_t	lookspring = {"lookspring","0", CVAR_ARCHIVE};
cvar_t	lookstrafe = {"lookstrafe","0", CVAR_ARCHIVE};
cvar_t	sensitivity = {"sensitivity","3", CVAR_ARCHIVE};

cvar_t	m_pitch = {"m_pitch","0.022", CVAR_ARCHIVE};
cvar_t	m_yaw = {"m_yaw","0.022", CVAR_ARCHIVE};
cvar_t	m_forward = {"m_forward","1", CVAR_ARCHIVE};
cvar_t	m_side = {"m_side","0.8", CVAR_ARCHIVE};

cvar_t	cl_maxpitch = {"cl_maxpitch", "90", CVAR_ARCHIVE}; //johnfitz -- variable pitch clamping
cvar_t	cl_minpitch = {"cl_minpitch", "-90", CVAR_ARCHIVE}; //johnfitz -- variable pitch clamping
cvar_t	cl_maxroll = {"cl_maxroll", "50", CVAR_ARCHIVE}; // configurable roll clamping

cvar_t cl_recordingdemo = {"cl_recordingdemo", "", CVAR_ROM};	//the name of the currently-recording demo.
cvar_t	cl_demo_format = {"cl_demo_format", "dem", CVAR_ARCHIVE};
cvar_t	cl_demo_minframes = {"cl_demo_minframes", "0", CVAR_ARCHIVE}; // abs(value) hides shorter demos; <0 also deletes just-finished short demos
cvar_t	cl_demoreel = {"cl_demoreel", "1", CVAR_ARCHIVE};
cvar_t	cl_confirmquit = {"cl_confirmquit", "2", CVAR_ARCHIVE}; // 0: never hold, 1: always hold, 2: hold with a map loaded
cvar_t	cl_demoreel_playback_controls = {"cl_demoreel_playback_controls", "0", CVAR_ARCHIVE};

cvar_t	cl_beams_polygons = {"cl_beams_polygons", "0", CVAR_ARCHIVE}; // woods #beamspoly
cvar_t	cl_truelightning = {"cl_truelightning", "0",CVAR_ARCHIVE}; // woods for #truelight
cvar_t	cl_lightning_zadjust = {"cl_lightning_zadjust", "16", CVAR_ARCHIVE}; // woods for #truelight
cvar_t	cl_chatmode = {"cl_chatmode","0", CVAR_ARCHIVE}; // woods #ezsay
cvar_t	cl_announce_transfer = {"cl_announce_transfer", "0", CVAR_ARCHIVE};
cvar_t  cl_afk = {"cl_afk", "0", CVAR_ARCHIVE }; // woods #smartafk
cvar_t  cl_idle = {"cl_idle", "0", CVAR_NONE }; // woods #smartafk
cvar_t  cl_idledisconnect = {"cl_idledisconnect", "0", CVAR_ARCHIVE }; // #idledisconnect minutes without input before disconnecting, 0 = off

/*
=====================
#idledisconnect

Leaves a remote server after cl_idledisconnect minutes with no keyboard, mouse
or gamepad input. The timer only runs while fully signed on as a player on a
server we are not hosting: demos, observers and listen/local games never count,
and becoming ineligible restarts the countdown.
=====================
*/
#define CL_IDLEDISCONNECT_WARN	30.0	// seconds of warning before the disconnect

static double	cl_idle_lastinput;	// realtime of the most recent user input
static double	cl_idle_since;		// start of the current eligible idle stretch
static qboolean	cl_idle_warned;
static qboolean	cl_idle_disconnected;	// left because of idling; holds off cl_idle until input returns

void CL_NoteUserInput (void)
{
	cl_idle_lastinput = realtime;
	cl_idle_disconnected = false;
}

double CL_LastUserInputTime (void)
{
	return cl_idle_lastinput;
}

qboolean CL_IdleDisconnectPending (void)
{
	return cl_idle_disconnected;
}

static qboolean CL_IdleDisconnectEligible (void)
{
	int slot;

	if (cl_idledisconnect.value <= 0)
		return false;
	if (cls.state != ca_connected || cls.signon != SIGNONS)
		return false;
	if (cls.demoplayback || cls.timedemo || sv.active)
		return false;
	if (cl.eyecam || cl.observer[0] == 'y')
		return false;

	slot = (cl.realviewentity ? cl.realviewentity : cl.viewentity) - 1;
	if (slot >= 0 && slot < cl.maxclients && cl.scores && cl.scores[slot].spectator)
		return false;

	return true;
}

void CL_IdleDisconnect_Frame (void)
{
	double timeout, idle, warnlead;

	if (!CL_IdleDisconnectEligible ())
	{
		cl_idle_since = realtime;
		cl_idle_warned = false;
		return;
	}

	if (cl_idle_lastinput > cl_idle_since)
	{
		cl_idle_since = cl_idle_lastinput;
		cl_idle_warned = false;
	}

	timeout = cl_idledisconnect.value * 60.0;
	idle = realtime - cl_idle_since;
	warnlead = q_min (CL_IDLEDISCONNECT_WARN, timeout * 0.5);

	if (!cl_idle_warned && idle >= timeout - warnlead)
	{
		cl_idle_warned = true;
		SCR_CenterPrint (va ("idle: disconnecting in %d seconds\nmove or press a key to stay", (int)ceil (timeout - idle)));
		Con_Printf ("idle: disconnecting in %d seconds unless there is input (cl_idledisconnect)\n", (int)ceil (timeout - idle));
	}

	if (idle >= timeout)
	{
		Con_Printf ("\nidle for %s: disconnecting (cl_idledisconnect)\n\n",
			va ("%g %s", cl_idledisconnect.value, cl_idledisconnect.value == 1 ? "minute" : "minutes"));
		cl_idle_disconnected = true;
		cl_idle_since = realtime;
		cl_idle_warned = false;
		Cbuf_AddText ("disconnect\n");
	}
}
cvar_t  r_rocketlight = {"r_rocketlight", "0", CVAR_ARCHIVE }; // woods #rocketlight
cvar_t  r_explosionlight = {"r_explosionlight", "0", CVAR_ARCHIVE}; // woods #explosionlight
cvar_t  cl_muzzleflash = {"cl_muzzleflash", "0", CVAR_ARCHIVE}; // woods #muzzleflash
cvar_t  cl_deadbodyfilter = {"cl_deadbodyfilter", "1", CVAR_ARCHIVE}; // woods #deadbody
cvar_t	cl_r2g = {"cl_r2g","0",CVAR_ARCHIVE}; // woods #r2g
cvar_t	cl_demoeyes = {"cl_demoeyes", "0", CVAR_ARCHIVE}; // woods #demoeyes (value = alpha, 0 = disabled)
cvar_t	cl_ctf_pub_modelswap = {"cl_ctf_pub_modelswap", "0", CVAR_ARCHIVE}; // woods #ctfpubmodels
cvar_t	cl_rot = {"cl_rot", "", CVAR_ARCHIVE}; // woods #clmrotate

cvar_t  w_switch = {"w_switch", "0", CVAR_ARCHIVE | CVAR_USERINFO}; // woods #autoweapon
cvar_t  b_switch = {"b_switch", "0", CVAR_ARCHIVE | CVAR_USERINFO}; // woods #autoweapon
cvar_t  f_status = {"f_status", "on", CVAR_ARCHIVE | CVAR_USERINFO}; // woods #flagstatus

cvar_t  cl_ambient = {"cl_ambient", "1", CVAR_ARCHIVE}; // woods #stopsound
cvar_t  r_coloredpowerupglow = {"r_coloredpowerupglow", "1", CVAR_ARCHIVE}; // woods
cvar_t  r_poweruplightflicker = {"r_poweruplightflicker", "0", CVAR_ARCHIVE};
cvar_t  cl_bobbing = {"cl_bobbing", "0", CVAR_ARCHIVE}; // woods (joequake #weaponbob)
cvar_t	cl_web_download_url = {"cl_web_download_url", "q1tools/q1tools.github.io", CVAR_ARCHIVE}; // woods #webdl
cvar_t	cl_web_download_url2 = { "cl_web_download_url2", "maps.quakeworld.nu", CVAR_ARCHIVE }; // woods #webdl
cvar_t	cl_autovote = {"cl_autovote", "0", CVAR_ARCHIVE}; // woods #autovote
cvar_t	cl_autovote_list = {"cl_autovote_list", "", CVAR_ARCHIVE}; // woods #autovote
cvar_t	cl_onload = {"cl_onload", "", CVAR_ARCHIVE}; // woods #onload
cvar_t	cl_contentfilter = {"cl_contentfilter", "0", CVAR_ARCHIVE}; // woods #contentfilter

client_static_t	cls;
client_state_t	cl;
// FIXME: put these on hunk?
lightstyle_t	cl_lightstyle[MAX_LIGHTSTYLES];
dlight_t		cl_dlights[MAX_DLIGHTS];

int				cl_numvisedicts;
int				cl_maxvisedicts;
entity_t		**cl_visedicts;

extern cvar_t	r_lerpmodels, r_lerpmove; //johnfitz
extern float	host_netinterval;	//Spike

extern cvar_t	allow_download; // woods #ftehack
extern cvar_t	sv_mapcrc; // woods #mapcrc
extern int		ctfpubflagprecache; // woods #ctfpubmodels
extern int		ctfpubhookprecache; // woods #ctfpubmodels
extern int		ctfpubhookchainprecache; // woods #ctfpubmodels
extern int		ctfpubhookweaponprecache; // woods #ctfpubmodels
extern qboolean	qeintermission; // woods #qeintermission
extern qboolean	crxintermission; // woods #crxintermission
extern qboolean	countdown; // woods #clearcrxcountdown
extern qboolean m_return_onerror;
extern char m_return_reason[32];

char			lastmphost[NET_NAMELEN]; // woods - connected server address
Uint64			maptime;		// woods connected map time #maptime

void Host_ConnectToLastServer_f(void); // woods use #connectlast for smarter reconnect
qboolean Host_GetLastServer(char *name, size_t namesize);

extern char lastconnected[3]; // woods #identify+
extern qboolean netquakeio; // woods
extern int retry_counter; // woods #ms

static void DL_FreeBlocks(void)
{
	dlblock_t *b = cls.download.dlblocks;

	while (b)
	{
		dlblock_t *next = b->next;
		Z_Free(b);
		b = next;
	}
	cls.download.dlblocks = NULL;
}

static void DLC_RequestDownloadChunks(void);
extern int grenadecache, rocketcache; // woods #r2g
extern qboolean pausedprint; // woods
extern int chat_setinfo_defer; // woods #chatinfo
static qboolean prediction_msg_shown = false; // woods #prednotify

static void CL_ClearTypingState(void)
{
	int i;

	Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "chat", "0");

	Host_CancelDeferredCall(chat_setinfo_defer); // woods #chatinfo
	chat_setinfo_defer = 0;

	if (!cl.scores || cl.maxclients <= 0)
		return;

	for (i = 0; i < cl.maxclients; i++)
		Info_SetKey(cl.scores[i].userinfo, sizeof(cl.scores[i].userinfo), "chat", "");
}

static const char cl_empty_userinfo[] = "";

const char *CL_GetSafeUserinfoForClientSlot(int playernum)
{
	if (!cl.scores || cl.maxclients <= 0 || playernum < 0 || playernum >= cl.maxclients)
		return cl_empty_userinfo;

	return cl.scores[playernum].userinfo;
}

const char *CL_GetSafeViewEntityUserinfo(void)
{
	return CL_GetSafeUserinfoForClientSlot(cl.viewentity - 1);
}

const char *CL_GetSafeRealViewEntityUserinfo(void)
{
	return CL_GetSafeUserinfoForClientSlot(cl.realviewentity - 1);
}

static qboolean CL_UserinfoValueEnabled(const char *value)
{
	return value[0] && q_strcasecmp(value, "off") && q_strcasecmp(value, "0") &&
		q_strcasecmp(value, "no") && q_strcasecmp(value, "n");
}

qboolean CL_UserinfoSpectating(const char *userinfo)
{
	char observer[16], star_observer[16], observing[64], spectator[16];

	Info_GetKey(userinfo, "observer", observer, sizeof(observer));
	Info_GetKey(userinfo, "*observer", star_observer, sizeof(star_observer));
	Info_GetKey(userinfo, "observing", observing, sizeof(observing));
	Info_GetKey(userinfo, "*spectator", spectator, sizeof(spectator));

	return CL_UserinfoValueEnabled(observer) || CL_UserinfoValueEnabled(star_observer) ||
		CL_UserinfoValueEnabled(observing) || atoi(spectator) > 0;
}

// In the game, rather than an empty slot or a spectator.
qboolean CL_ScoreIsPlaying(const scoreboard_t *score)
{
	return score->name[0] && !score->spectator && score->frags != -99 &&
		!CL_UserinfoSpectating(score->userinfo);
}

// Players on the server, without spectators. others, if given, receives how
// many of them are not us.
int CL_CountPlayers(int *others)
{
	int i, count = 0, other_count = 0;

	for (i = 0; cl.scores && i < cl.maxclients; i++)
	{
		if (!CL_ScoreIsPlaying(&cl.scores[i]))
			continue;
		count++;
		if (i != cl.playerentity - 1)
			other_count++;
	}
	if (others)
		*others = other_count;
	return count;
}

qboolean CL_ScoreboardNameHasReadyStatus(const char *name)
{
	static const char qfReady[6] = { 210, 229, 225, 228, 249, '\0' };

	return name && (strstr(name, qfReady) || strstr(name, "Ready"));
}

qboolean CL_LocalPlayerHasReadyStatus(void)
{
	int playernum = cl.realviewentity - 1;

	if (!cl.scores || cl.maxclients <= 0 || playernum < 0 || playernum >= cl.maxclients)
		return false;

	return CL_ScoreboardNameHasReadyStatus(cl.scores[playernum].name);
}

void CL_ClearTrailStates(void)
{
	int i;
	for (i = 0; i < cl.num_statics; i++)
	{
		PScript_DelinkTrailstate(&(cl.static_entities[i].ent->trailstate));
		PScript_DelinkTrailstate(&(cl.static_entities[i].ent->emitstate));
	}
	for (i = 0; i < cl.max_edicts; i++)
	{
		PScript_DelinkTrailstate(&(cl.entities[i].trailstate));
		PScript_DelinkTrailstate(&(cl.entities[i].emitstate));
	}
	for (i = 0; i < MAX_BEAMS; i++)
	{
		PScript_DelinkTrailstate(&(cl_beams[i].trailstate));
	}
	CL_ClearSpriteEffects();
}

void CL_FreeState(void)
{
	int i;
	while (cl.itemtimers)
	{
		struct itemtimer_s *timer = cl.itemtimers;
		cl.itemtimers = timer->next;
		R_ClearItemTimerDecal(timer);
		Z_Free(timer->timername);
		Z_Free(timer);
	}
	for (i = 0; i < MAX_CL_STATS; i++)
		free(cl.statss[i]);
	CL_ClearTrailStates();
	PR_ClearProgs(&cl.qcvm);
	free(cl.static_entities);
	free(cl.ssqc_to_csqc);
	free(cl.active_entities);
	memset (&cl, 0, sizeof(cl));
}

/*
=====================
CL_ClearState

=====================
*/
static qboolean cl_ctfpug_any_swapped = false;
static double cl_last_advance_realtime = 0.0;
static double cl_last_render_time = 0.0;

#define CL_PHASE_CMD_RING	256
#define CL_PHASE_CMD_MASK	(CL_PHASE_CMD_RING - 1)

/* cl_lowlatency 2 tuning, in seconds unless noted. */
#define CL_PHASE_MARGIN_MIN		0.0024	// how early a move should reach the server on a steady link
#define CL_PHASE_MARGIN_MAX		0.0055
#define CL_PHASE_MARGIN_FRAC	0.36	// ... and at most this much of the send interval
#define CL_PHASE_MARGIN_WIDE	0.45	// ... once moves keep arriving late (half is no earlier than not steering)
#define CL_PHASE_LOCK_ERR		0.0012
#define CL_PHASE_JITTER_OFF		0.0030	// snapshot jitter that stops steering
#define CL_PHASE_JITTER_ON		0.0020	// ... and that lets it resume
#define CL_PHASE_JITTER_HOLD	0.5
#define CL_PHASE_SWEEP_STEP		0.0005	// per send
#define CL_PHASE_SWEEP_SPAN		1.15	// send intervals
#define CL_PHASE_SWEEP_PERIOD	20.0
#define CL_PHASE_SWEEP_SOON		4.0		// when the last one found the RTT had moved
#define CL_PHASE_EXTRA_STEP		0.00085	// margin added when moves keep arriving late
#define CL_PHASE_EXTRA_DECAY	0.000004	// per clean tick
#define CL_PHASE_CLEAN_TICKS	144
#define CL_PHASE_TRIAL_TICKS	288
#define CL_PHASE_TRIAL_MISSES	6		// per CL_PHASE_TRIAL_TICKS
#define CL_PHASE_CAPPED_MISSES	3		// ... once the margin is as wide as it goes
#define CL_PHASE_MISS_COST		0.2		// one tick in 100 without a fresh move is worth 2 ms of server wait
#define CL_PHASE_HOLD_MIN		30.0
#define CL_PHASE_HOLD_MAX		240.0

typedef enum
{
	PHASE_OFF_MODE,			// cl_lowlatency is below 2
	PHASE_OFF_SESSION,		// local game, demo, or not spawned
	PHASE_OFF_LAG,
	PHASE_OFF_SENDRATE,
	PHASE_OFF_WARMUP,
	PHASE_OFF_STALLED,
	PHASE_OFF_SRVRATE,
	PHASE_OFF_RATIO,
	PHASE_OFF_NOACKS,
	PHASE_OFF_JITTER,
	PHASE_OFF_FALLBACK,
	PHASE_CALIBRATING,
	PHASE_ACQUIRING,
	PHASE_LOCKED
} cl_phase_status_t;

typedef enum
{
	PHASE_CMD_FREE,
	PHASE_CMD_LOCKED,		// sent on target, so cmd_send_lead is valid
	PHASE_CMD_SWEEP
} cl_phase_cmd_t;

/* How sends are scheduled while judging whether steering helps. */
typedef enum
{
	PHASE_ARM_ADAPT,		// normal: steer, margin follows late moves
	PHASE_ARM_TRY_TIGHT,	// measuring: steer with no extra margin
	PHASE_ARM_TRY_FREE,		// measuring: no steering, as cl_lowlatency 1
	PHASE_ARM_HOLD_WIDE,	// the winner, kept until hold_until
	PHASE_ARM_HOLD_TIGHT,
	PHASE_ARM_HOLD_FREE
} cl_phase_arm_t;

typedef struct
{
	double		last_snap_wall;
	double		last_snap_svtime;
	double		srv_interval;
	double		snap_jitter;
	int			stable_snaps;
	int			skipped_snaps;
	qboolean	jitter_veto;
	double		jitter_veto_wall;

	double		cmd_send_wall[CL_PHASE_CMD_RING];
	double		cmd_send_lead[CL_PHASE_CMD_RING];	// send -> ack time this move was aimed at
	int			cmd_send_seq[CL_PHASE_CMD_RING];
	unsigned char cmd_send_state[CL_PHASE_CMD_RING];
	int			last_sent_seq;
	int			last_acked_seq;
	int			tick_acked_seq;		// last_acked_seq as of the previous snapshot
	double		last_hitch_wall;

	double		pext_est_rtt;
	double		pext_est_wall;
	double		pext_step_wall;
	int			pext_cliff_streak;

	qboolean	sweeping;
	qboolean	sweep_pending;		// sent, waiting for the last acks
	double		sweep_swept;
	double		sweep_min;
	int			sweep_samples;
	int			sweep_last_seq;
	double		sweep_wall;
	double		sweep_next_wall;

	double		extra_margin;
	double		extra_wall;
	int			late_recent;		// ticks left in which another late move counts as a repeat
	qboolean	margin_capped;

	cl_phase_arm_t arm;
	double		arm_wall;
	int			arm_ticks;
	int			arm_misses;
	double		arm_margin;			// summed over arm_ticks
	int			bad_windows;
	int			good_windows;
	double		wide_cost;
	double		tight_cost;
	double		hold_time;
	double		hold_until;

	cl_phase_status_t status;
	double		status_wall;
	double		net_interval;
	double		locked_dt;
	double		margin;
	double		err;
	double		release_shift;		// how much earlier to slide sends after letting go
	qboolean	phase_locked;
	int			stat_mode;
	int			stat_ticks;			// recent, halved as they fill
	int			stat_misses;
	int			stat_sends;
	int			stat_locked;
	int			total_fallbacks;
} cl_phase_state_t;

static cl_phase_state_t cl_phase;

void CL_ClearState (void)
{
	cl_last_advance_realtime = 0.0;
	cl_last_render_time = 0.0;
	memset (&cl_phase, 0, sizeof (cl_phase));
	CL_ClearLagMoves (); // woods #pqlag -- never send old-map moves on the new map
	SCR_CenterPrintClear ();	// covers disconnect -> playdemo; a plain disconnect keeps a kick reason readable
	SCR_ClearDamageNumbers (); // woods #damagenumbers
	memset (&cl_csqcstatus, 0, sizeof (cl_csqcstatus));	// cl_status mustn't show the last server's csqc during signon
	cl_ctfpug_any_swapped = false;
	CL_Translate_MapChanged();
	SCR_ResetTitle ();

	if (cl.qcvm.extfuncs.CSQC_Shutdown)
	{
		PR_SwitchQCVM(&cl.qcvm);
		PR_ExecuteProgram(qcvm->extfuncs.CSQC_Shutdown);
		qcvm->extfuncs.CSQC_Shutdown = 0;
		PR_SwitchQCVM(NULL);
	}

	Cvar_MapLock_RestoreAll ();
	V_MapScoped_RestoreServerStuff ();

	if (!sv.active)
		Host_ClearMemory ();

// wipe the entire cl structure
	CL_FreeState();

	SZ_Clear (&cls.message);

// clear other arrays
	memset (cl_dlights, 0, sizeof(cl_dlights));
	R_ClearMapDlights ();
	memset (cl_lightstyle, 0, sizeof(cl_lightstyle));
	memset (cl_temp_entities, 0, sizeof(cl_temp_entities));
	memset (cl_beams, 0, sizeof(cl_beams));

	//johnfitz -- cl_entities is now dynamically allocated
	cl.max_edicts = CLAMP (MIN_EDICTS,(int)max_edicts.value,MAX_EDICTS);
	cl.entities = (entity_t *) Hunk_AllocName (cl.max_edicts*sizeof(entity_t), "cl_entities");
	//johnfitz

	//Spike -- this stuff needs to get reset to defaults.
	cl.csqc_sensitivity = 1;

	cl.viewent.netstate = nullentitystate;
#ifdef PSET_SCRIPT
	PScript_MapCleanup();	//keeps parsed particle configs; full PScript_Shutdown only at engine shutdown
#endif

	RSceneCache_Shutdown();

	if (!sv.active)
		Draw_ReloadTextures(false);
}

/*
=====================
CL_Connect Helpers
=====================
*/
typedef struct
{
	qboolean active;
	char host[NET_NAMELEN];
} cl_pending_connect_t;

static cl_pending_connect_t cl_pending_connect = {false, {0}};
static char cl_lasthost[NET_NAMELEN];
static qboolean cl_next_connect_from_menu = false;
static qboolean cl_portpingprobe_reconnecting = false;
static char cl_portpingprobe_pending_host[NET_NAMELEN];
static char cl_portpingprobe_deferred_host[NET_NAMELEN];
static qboolean cl_portpingprobe_bypass = false;

static void CL_ClearConnectReturnState(void)
{
	m_return_onerror = false;
	m_return_reason[0] = '\0';
}

/*
connect timing diagnostics (developer 1) -- marks wall-clock phases of the
connect sequence so slow connects can be attributed (dns/handshake, signon
data transfer, precache/load, first update)
*/
static double cl_conntime_start; // nonzero while a connect is being timed
static double cl_conntime_last;

void CL_ConnectTimingBegin (void)
{
	cl_conntime_start = cl_conntime_last = Sys_DoubleTime ();
}

void CL_ConnectTimingMark (const char *phase)
{
	double now;
	if (!cl_conntime_start)
		return;
	now = Sys_DoubleTime ();
	Con_DPrintf ("connect timing: %-24s +%7.1fms  (total %7.1fms)\n",
		phase, (now - cl_conntime_last) * 1000.0, (now - cl_conntime_start) * 1000.0);
	cl_conntime_last = now;
}

static void CL_ConnectTimingCancel (void)
{
	cl_conntime_start = 0;
	cl_conntime_last = 0;
}

void CL_ConnectTimingEnd (void)
{
	if (!cl_conntime_start)
		return;
	CL_ConnectTimingMark ("in game");
	CL_ConnectTimingCancel();
}

void CL_MarkNextConnectFromMenu(void)
{
	cl_next_connect_from_menu = true;
}

qboolean CL_ConsumeNextConnectFromMenu(void)
{
	qboolean from_menu = cl_next_connect_from_menu;
	cl_next_connect_from_menu = false;
	return from_menu;
}

static const char *CL_PrepareConnectHost(const char *host)
{
	if (!host)
	{
		host = cl_lasthost;
		if (!*host)
		{
			if (!Host_GetLastServer(cl_lasthost, sizeof(cl_lasthost)))
				return NULL;

			host = cl_lasthost;
			Con_Printf("using server history\n");
		}
	}
	else
	{
		q_strlcpy(cl_lasthost, host, sizeof(cl_lasthost));
	}

	return host;
}

static void CL_PrintConnectingMessage(const char *host)
{
	char addressip[70] = {'\0'};
	char local_verbose[MAX_SERVER_ADDRESS_LEN * 2];
	int numaddresses;
	qhostaddr_t addresses[16];
	qboolean is_local;

	is_local = !strcmp(host, "local") || !strcmp(host, "localhost");
	if (is_local && sv.active && svs.maxclients == 1)
		return;

	numaddresses = NET_ListAddresses(addresses, sizeof(addresses) / sizeof(addresses[0]));
	if (numaddresses && !strstr(addresses[0], "["))
	{
		q_strlcpy(addressip, " -- ", sizeof(addressip));
		q_strlcat(addressip, addresses[0], sizeof(addressip));
	}

	if (is_local)
	{
		q_strlcpy(local_verbose, host, sizeof(local_verbose));
		q_strlcat(local_verbose, addressip, sizeof(local_verbose));
	}
	else
	{
		net_endpoint_t endpoint;
		char numeric_target[MAX_SERVER_ADDRESS_LEN];

		if (NET_ParseEndpoint(host, net_hostport, &endpoint) &&
			NET_FormatEndpoint(&endpoint, true, numeric_target, sizeof(numeric_target)))
		{
			NET_HostnameCache_FormatDetailedDisplay(numeric_target, net_hostport,
				local_verbose, sizeof(local_verbose));
		}
		else
			q_strlcpy(local_verbose, host, sizeof(local_verbose));
	}

	if (is_local && !strstr(host, ":"))
		Con_Printf("connecting to ^m%s:%i\n", local_verbose, net_hostport);
	else
		Con_Printf("connecting to ^m%s\n", local_verbose);
}

static void CL_PrintConnectFailureHints(void)
{
	Con_Printf("\nsyntax: connect server:port (port is optional)\n");
	if (net_hostport != 26000)
		Con_Printf("\nTry using port 26000\n");
}

void CL_PrintWrongGameDirWarning(void)
{
	const char *curgame;
	const char *servergame;

	if (!cl.wronggamedir)
		return;

	curgame = COM_GetGameNames(false);
	if (!*curgame)
		curgame = COM_GetGameNames(true);

	servergame = cl.server_gamedir;
	if (!*servergame)
		servergame = "(unknown)";

	Con_Warning("Server is using a different gamedir.\n");
	Con_Warning("Current: %s\n", curgame);
	Con_Warning("Server: %s\n", servergame);
	Con_Warning("You will probably want to switch gamedir to match the server.\n");
}

static void CL_MaybePrintLateWrongGameDirWarning(void)
{
	if (!cl.wronggamedir || cl.wronggamedir_latewarned)
		return;

	if (cl.suppressed_model_precache_warnings == 0 && cl.suppressed_sound_precache_warnings == 0)
		return;

	CL_PrintWrongGameDirWarning();
	if (cl.suppressed_model_precache_warnings && cl.suppressed_sound_precache_warnings)
	{
		Con_Warning("Suppressed %d missing model warnings and %d missing sound warnings caused by the gamedir mismatch.\n",
			cl.suppressed_model_precache_warnings, cl.suppressed_sound_precache_warnings);
	}
	else if (cl.suppressed_model_precache_warnings)
	{
		Con_Warning("Suppressed %d missing model warnings caused by the gamedir mismatch.\n",
			cl.suppressed_model_precache_warnings);
	}
	else
	{
		Con_Warning("Suppressed %d missing sound warnings caused by the gamedir mismatch.\n",
			cl.suppressed_sound_precache_warnings);
	}

	cl.wronggamedir_latewarned = true;
}

static void CL_FinalizeConnection(struct qsocket_s *netcon, const char *host)
{
	CL_ConnectTimingMark("handshake accepted");
	CL_ClearConnectReturnState();
	cls.netcon = netcon;
	CL_ResetCSProgsDownload();	// csprogs retries are per connection
	Con_DPrintf("CL_EstablishConnection: connected to %s\n", host);

	cls.demonum = -1;
	cls.state = ca_connected;

	if ((cl_autodemo.value == 3 || cl_autodemo.value == 4) && cls.demorecording)
		Cbuf_AddText("stop\n");

	SCR_BeginLoadingPlaque();
	cl.protocol_dpdownload = false;
	cls.signon = 0;
	MSG_WriteByte(&cls.message, clc_nop);

	NET_HostnameCache_RecordSuccessfulConnection(host, netcon);
	q_strlcpy(lastmphost, host, sizeof(lastmphost));
	ServerHistory_Record(host);
	NET_PortPingProbe_NotifyConnectionChanged();

	if (cl_portpingprobe_reconnecting)
	{
		cl_portpingprobe_reconnecting = false;
		cl_portpingprobe_pending_host[0] = '\0';
	}
	else if (NET_PortPingProbe_GetMode() == 1 &&
		q_strcasecmp(host, "local") && q_strcasecmp(host, "localhost") &&
		!NET_WebSocketSchemeLength(host, NULL))
	{
		q_strlcpy(cl_portpingprobe_pending_host, host,
			sizeof(cl_portpingprobe_pending_host));
	}
}

static qboolean CL_CancelConnectInternal(qboolean clear_return_state)
{
	qboolean was_pending;

	if (!cl_pending_connect.active && !NET_DatagramConnectPending())
		return false;

	was_pending = cl_pending_connect.active || NET_DatagramConnectPending();
	NET_DatagramConnectCancel();
	cl_pending_connect.active = false;
	cl_pending_connect.host[0] = '\0';
	CL_ConnectTimingCancel();
	if (was_pending)
		cl_portpingprobe_reconnecting = false;

	if (clear_return_state)
		CL_ClearConnectReturnState();

	return true;
}

qboolean CL_CancelConnect(void)
{
	return CL_CancelConnectInternal(true);
}

qboolean CL_CancelPortPingProbe(void)
{
	portpingprobe_status_t status = NET_PortPingProbe_GetStatus();

	if (status != PORTPINGPROBE_PROBING && status != PORTPINGPROBE_ABORT)
		return false;

	cl_portpingprobe_pending_host[0] = '\0';
	cl_portpingprobe_deferred_host[0] = '\0';
	cl_portpingprobe_reconnecting = false;
	NET_PortPingProbe_RequestAbort();
	return true;
}

static qboolean CL_HandlePortPingProbe(const char *target)
{
	portpingprobe_status_t probe_status;
	qboolean is_local;

	if (!target || !*target)
		return false;
	if (cl_portpingprobe_bypass)
		return false;

	if (!NET_PortPingProbe_IsEnabled())
	{
		if (NET_PortPingProbe_GetStatus() == PORTPINGPROBE_COMPLETED)
			NET_PortPingProbe_ConsumeCompleted(NULL);
		return false;
	}

	is_local = !q_strcasecmp(target, "local") || !q_strcasecmp(target, "localhost");
	if (is_local)
		return false;
	if (NET_WebSocketSchemeLength(target, NULL))
		return false;
	if (NET_PortPingProbe_GetMode() == 1 &&
		NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE)
		return false;

	probe_status = NET_PortPingProbe_GetStatus();
	if (probe_status == PORTPINGPROBE_IDLE)
		return NET_PortPingProbe_Start(target, false);

	if (probe_status == PORTPINGPROBE_PROBING || probe_status == PORTPINGPROBE_ABORT)
	{
		q_strlcpy(cl_portpingprobe_deferred_host, target,
			sizeof(cl_portpingprobe_deferred_host));
		NET_PortPingProbe_RequestAbortQuietly();
		return true;
	}

	if (probe_status == PORTPINGPROBE_COMPLETED)
	{
		if (!NET_PortPingProbe_ConsumeCompleted(target))
			return NET_PortPingProbe_Start(target, false);
		if (NET_PortPingProbe_GetMode() == 1)
			cl_portpingprobe_reconnecting = true;
	}

	return false;
}

qboolean CL_BeginConnect(const char *host)
{
	const char *target;
	const char *connect_target;
	qboolean preserve_return_state;
	struct qsocket_s *immediate = NULL;

	if (cls.state == ca_dedicated || cls.demoplayback)
		return false;

	target = CL_PrepareConnectHost(host);
	if (!target)
		return false;

	if (CL_HandlePortPingProbe(target))
		return true;

	preserve_return_state = CL_ConsumeNextConnectFromMenu();
	connect_target = NET_ResolveCacheName(target);
	if (!preserve_return_state)
		CL_ClearConnectReturnState();

	CL_CancelConnectInternal(false);
	CL_DisconnectInternal(target);
	CL_PrintConnectingMessage(target);
	CL_ConnectTimingBegin();

	immediate = NET_ConnectNoSlist(target, true);
	if (immediate)
	{
		CL_FinalizeConnection(immediate, target);
		return true;
	}

	if (!NET_DatagramConnectStart(connect_target))
	{
		cl_portpingprobe_reconnecting = false;
		CL_ConnectTimingCancel();
		CL_PrintConnectFailureHints();
		return false;
	}

	cl_pending_connect.active = true;
	q_strlcpy(cl_pending_connect.host, target, sizeof(cl_pending_connect.host));
	return true;
}

void CL_ConnectFrame(void)
{
	net_connect_result_t result;
	struct qsocket_s *netcon = NULL;
	const char *reason = NULL;
	char deferred_host[NET_NAMELEN];

	/* Reap canceled DNS jobs even if no connection is currently pending. */
	NET_DatagramConnectMaintenance();

	if (!cl_pending_connect.active)
	{
		if (cl_portpingprobe_deferred_host[0] &&
			NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE)
		{
			q_strlcpy(deferred_host, cl_portpingprobe_deferred_host,
				sizeof(deferred_host));
			cl_portpingprobe_deferred_host[0] = '\0';
			cl_portpingprobe_bypass = true;
			CL_BeginConnect(deferred_host);
			cl_portpingprobe_bypass = false;
		}
		return;
	}

	result = NET_DatagramConnectFrame(&netcon, &reason);
	if (result == NET_CONNECT_PENDING)
		return;

	cl_pending_connect.active = false;

	if (result == NET_CONNECT_COMPLETE && netcon)
	{
		CL_FinalizeConnection(netcon, cl_pending_connect.host);
		cl_pending_connect.host[0] = '\0';
		return;
	}

	if (reason && *reason)
		Con_Printf("%s\n", reason);

	CL_ConnectTimingCancel();
	cl_portpingprobe_reconnecting = false;
	CL_PrintConnectFailureHints();
	cl_pending_connect.host[0] = '\0';
}

/*
=====================
CL_Disconnect

Sends a disconnect message to the server
This is also called on Host_Error, so it shouldn't cause any errors
=====================
*/
static void CL_WriteTransferAnnouncement(const char *host)
{
	net_endpoint_t endpoint, connected;
	char destination[MAX_SERVER_ADDRESS_LEN];
	char previous[MAX_SERVER_ADDRESS_LEN];
	char command[MAX_SERVER_ADDRESS_LEN + 32];
	const char *resolved, *previoushost = lastmphost;
	const unsigned char *scan;

	if (!cl_announce_transfer.value || !host || !*host ||
		cls.state != ca_connected || cls.signon != SIGNONS ||
		cls.demoplayback || !cls.netcon || cl.maxclients <= 1 || sv.active)
		return;

	host = NET_ResolveCacheName(host);
	resolved = NET_QSocketGetResolvedAddressString(cls.netcon);
	// An omitted old port belongs to the live socket, even if "port" has changed.
	if (NET_ParseEndpoint(resolved, net_hostport, &connected) &&
		NET_ParseEndpoint(lastmphost, connected.port, &endpoint) &&
		NET_FormatEndpoint(&endpoint, true, previous, sizeof(previous)))
		previoushost = previous;
	if (!q_strcasecmp(host, "local") ||
		NET_HostnameCache_AddressesMatch(host, previoushost, net_hostport) ||
		NET_HostnameCache_AddressesMatch(host, resolved, net_hostport))
		return;

	if (NET_ParseEndpoint(host, net_hostport, &endpoint))
	{
		if (!NET_FormatEndpoint(&endpoint, true, destination, sizeof(destination)))
			return;
	}
	else if (NET_WebSocketSchemeLength(host, NULL) && strlen(host) < sizeof(destination))
		q_strlcpy(destination, host, sizeof(destination));
	else
		return;

	// Keep the destination inside a single quoted chat command, including WS paths.
	for (scan = (const unsigned char *)destination; *scan; scan++)
		if (*scan < 32 || *scan >= 127 || *scan == '"' || *scan == '\\')
			return;

	q_snprintf(command, sizeof(command), "say \"moving to %s\"\n", destination);
	MSG_WriteByte(&cls.message, clc_stringcmd);
	MSG_WriteString(&cls.message, command);
}

static void CL_DisconnectInternal(const char *transferhost)
{
	PR_CSQC_EndGame();
	cl.sysinfo_reply.pending = false;
	CL_Translate_Reset();
	CL_ConnectTimingCancel();
	CL_AsyncDownload_Cancel();
	cl_portpingprobe_pending_host[0] = '\0';
	cl_portpingprobe_deferred_host[0] = '\0';
	NET_PortPingProbe_NotifyConnectionChanged();
	NET_PortPingProbe_RequestAbort();
	CL_CancelConnect();
	CL_ClearTypingState();
	CL_ResetLagMoves(); // woods #pqlag
	cls.netdrops_request_time = 0; // woods - drop any pending netdrops timeout

	// Idempotent with CL_StopPlayback; needed for non-demo disconnect paths.
	Cvar_MapLock_RestoreAll ();
	V_MapScoped_RestoreServerStuff ();

	if (key_dest == key_message)
		Key_EndChat ();	// don't get stuck in chat mode

// stop sounds (especially looping!)
	S_StopAllSounds (true, false);
	BGM_Pause ();
	CL_OptionalDownloadCache_ClearPending();

// if running a local server, shut it down
	if (cls.demoplayback)
		CL_StopPlayback ();
	else if (cls.state == ca_connected)
	{
		if (cls.demorecording)
			CL_StopRecording ();

		Con_DPrintf ("Sending clc_disconnect\n");
		SZ_Clear (&cls.message);
		// One packet makes the server process chat before disconnect, without a wait.
		CL_WriteTransferAnnouncement(transferhost);
		MSG_WriteByte (&cls.message, clc_disconnect);
		NET_SendUnreliableMessage (cls.netcon, &cls.message);
		SZ_Clear (&cls.message);
		NET_Close (cls.netcon);
		cls.netcon = NULL;

		cls.state = ca_disconnected;
		if (sv.active)
			Host_ShutdownServer(false);
	}

	cls.demoplayback = cls.timedemo = false;
	cls.demoreelplayback = false;
	cls.demopaused = false;
	cls.signon = 0;
	cls.netcon = NULL;
	if (cls.download.file)
	{
		fclose(cls.download.file);
		if (cls.download.chunked)
			unlink(cls.download.temp);
	}
	DL_FreeBlocks();
	memset(&cls.download, 0, sizeof(cls.download));
	cls.download.percent = -1.0f;
	cl.intermission = 0;
	cl.forceunderwater = false;
	cl.worldmodel = NULL;
	R_ClearMapDlights ();
	cl.sendprespawn = false;
	memset(lastconnected, '\0', sizeof(lastconnected)); // woods #identify+
	cl.matchinp = 0; // woods
	cls.demo_had_overtime = false;
	cls.demo_marker_count = 0;
	cls.demo_record_frame_count = 0;
	netquakeio = false; // woods
	CL_ClearIgnoredChats();

	Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*mapmismatch", ""); // clear -- woods #mapcrc

	if (cl.modtype == 1 || cl.modtype == 4)
		Cbuf_AddText("setinfo observing off\n"); // woods
	pausedprint = false;  // woods
	countdown = false; // woods #clearcrxcountdown
	cl.match_pause_time = 0; // woods
	prediction_msg_shown = false; // woods #prednotify
	Host_ClearDockPlayers (); // woods #playerbadge
	V_ResetEffects ();
}

void CL_Disconnect (void)
{
	CL_DisconnectInternal(NULL);
}

void CL_Disconnect_f (void)
{
	CL_Disconnect ();
	BGM_Stop ();
	CDAudio_Stop ();
	if (sv.active)
		Host_ShutdownServer (false);
}


/*
=====================
CL_EstablishConnection

Host should be either "local" or a net address to be passed on
=====================
*/
void CL_EstablishConnection (const char *host)
{
	const char *target;
	struct qsocket_s *netcon;

	if (cls.state == ca_dedicated)
		return;

	if (cls.demoplayback)
		return;

	target = CL_PrepareConnectHost(host);
	if (!target)
		return;

	CL_CancelConnectInternal(false);
	CL_DisconnectInternal(target);
	CL_PrintConnectingMessage(target);
	CL_ConnectTimingBegin();

	netcon = NET_Connect(target);
	if (!netcon)
	{
		CL_ConnectTimingCancel();
		CL_PrintConnectFailureHints();
		Host_Error("connect failed");
	}
	CL_FinalizeConnection(netcon, target);
}

void CL_SendInitialUserinfo(void *ctx, const char *key, const char *val)
{
	if (*key == '*' && strcmp(key, "*ver"))
		return;	//servers don't like that sort of userinfo key

	if (!strcmp(key, "name"))
		return;	//already unconditionally sent earlier.
	MSG_WriteByte (&cls.message, clc_stringcmd);
	MSG_WriteString (&cls.message, va("setinfo \"%s\" \"%s\"\n", key, val));
}

void CL_DeferredExecConfig (void *cfgname) // woods #execdelay -- runs on the main thread via Host_DeferCall
{
	COM_ExecConfigFile ((const char *)cfgname); // exec some configs based on serverinfo, hybrid uses userinfo
}

static qboolean CL_ServerinfoIsCTFPug (void)
{
	char mode[16];
	char playmode[16];

	Info_GetKey (cl.serverinfo, "mode", mode, sizeof(mode));
	Info_GetKey (cl.serverinfo, "playmode", playmode, sizeof(playmode));

	return (!q_strcasecmp(mode, "ctf") && !q_strcasecmp(playmode, "pug"));
}

static void CL_UpdatePlaymodeFromServerinfo (void)
{
	char playmode[16];
	const char *val;

	val = Info_GetKey (cl.serverinfo, "playmode", playmode, sizeof(playmode));
	cl.playmode = 0;

	if (!q_strcasecmp(val, "match"))
		cl.playmode = 1;
	else if (!q_strcasecmp(val, "ffa") || !q_strcasecmp(val, "pug") ||
		!q_strcasecmp(val, "normal") || !q_strcasecmp(val, "pub"))
		cl.playmode = 2;
	else if (!q_strcasecmp(val, "practice"))
		cl.playmode = 3;
}

/*
=====================
CL_SignonReply

An svc_signonnum has been received, perform a client side setup
=====================
*/
void CL_SignonReply (void)
{
	char 	str[8192];

	Con_DPrintf ("CL_SignonReply: %i\n", cls.signon);

	switch (cls.signon)
	{
	case 1:
		CL_ConnectTimingMark("signon 1 received");
		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, va("name \"%s\"\n", cl_name.string));

		Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*ver", ENGINE_NAME_AND_VER); // woods, allow initial only #*ver

		cl.sendprespawn = true;
		break;

	case 2:
		CL_ConnectTimingMark("signon 2 (baselines)");

		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, va("color %i %i\n", (int)cl_topcolor.value, (int)cl_bottomcolor.value));

		//if (*cl.serverinfo) // woods, for qe fte compat, fte doesnt send serverinfo in nq emulation?
			Info_Enumerate(cls.userinfo, CL_SendInitialUserinfo, NULL);

		MSG_WriteByte (&cls.message, clc_stringcmd);
		sprintf (str, "spawn %s", cls.spawnparms);
		MSG_WriteString (&cls.message, str);
		break;

	case 3:
		CL_ConnectTimingMark("signon 3 (spawninfo)");
		CL_SpawnClientLightCandles ();
		MSG_WriteByte (&cls.message, clc_stringcmd);
		MSG_WriteString (&cls.message, "begin");
		Cache_Report ();		// print remaining memory
		break;

	case 4:
		CL_ConnectTimingEnd();
		cl.spawntime = cl.mtime[0];
		SCR_EndLoadingPlaque ();		// allow normal screen updates

		if (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected && !cl_ambient.value) // woods for no background sounds #stopsound
			Cmd_ExecuteString("stopsound\n", src_command);
		if (!cls.demoplayback && !cls.demorecording &&
			(cl_autodemo.value == 1 ||
				(cl_autodemo.value == 3 && cl.gametype == GAME_DEATHMATCH) ||
				cl_autodemo.value == 4))
		{
			Cbuf_AddText("record\n");
		}
		if (VID_HasMouseOrInputFocus())
			key_dest = key_game; // woods exit console on server connect
		maptime = SDL_GetTicks(); // woods connected map time #maptime

		if (registered.value == 0) // woods #pak0only
			Con_Printf("\n^mWarning:^m emulating shareware mode, install pak1.pak assets to enable all client features\n\n");

		qeintermission = false; // woods #qeintermission
		crxintermission = false; // woods #crxintermission
		countdown = false; // woods #clearcrxcountdown
		pausedprint = false; // woods
		cl.match_pause_time = 0; // woods

		cl.realviewentity = cl.viewentity; // woods -- eyecam reports wrong viewentity, lets record real one
		CL_UpdateEyecam ();
		CL_AnnouncePQLagOnSpawn (); // woods #pqlag -- announce carried-over lag once spawned

		strncpy(cl.observer, "n", sizeof(cl.observer));

		if (COM_ConfigFileExists("connect.cfg", NULL))
			Host_DeferCall(0.9, CL_DeferredExecConfig, (void *)"connect.cfg"); // delayed exec after connect #execdelay

		const char* val;
		const char* val2;

		char buf[10]; // woods #modtype [crx/crmod server check]
		char bufn[16];
		val = Info_GetKey(cl.serverinfo, "mod", buf, sizeof(buf));
		val2 = Info_GetKey(cl.serverinfo, "modname", bufn, sizeof(bufn));
		if ((q_strcasestr(val, "crx") && val[0] != 'q') || q_strcasestr(val2, "crmod"))
		{
			cl.modtype = 1;
			strncpy(cl.observer, "n", sizeof(cl.observer));
		}

		char buf2[10]; // woods #modtype [FTE server check]
		val = Info_GetKey(cl.serverinfo, "*version", buf2, sizeof(buf2));
		if (strstr(val, "FTE"))
			cl.modtype = 5;

		char buf6[10]; // woods #servertype
		val = Info_GetKey(cl.serverinfo, "*version", buf6, sizeof(buf6));
		if (!strncmp(val, "QSS-M", 5))
			cl.server = 1;

		// woods lets detect the mode of the server for hybrid/nq crx

		char buf3[16];
		val = Info_GetKey(cl.serverinfo, "mode", buf3, sizeof(buf3));

		// woods lets 

		if (!q_strcasecmp(val, "ctf"))
		{
			cl.modetype = 1;
			if (COM_ConfigFileExists("ctf.cfg", NULL))
				Host_DeferCall(1.0, CL_DeferredExecConfig, (void *)"ctf.cfg"); // delayed exec after connect #execdelay
		}
		if (!strcmp(val, "dm") || !strcmp(val, "ffa"))
		{
			cl.modetype = 2;
			if (COM_ConfigFileExists("dm.cfg", NULL))
				Host_DeferCall(1.0, CL_DeferredExecConfig, (void *)"dm.cfg"); // delayed exec after connect #execdelay
		}
		if (!q_strcasecmp(val, "ra") || !q_strcasecmp(val, "rocketarena"))
			cl.modetype = 3;
		if (!q_strcasecmp(val, "ca") || !q_strcasecmp(val, "clanarena"))
			cl.modetype = 4;
		if (!q_strcasecmp(val, "airshot"))
			cl.modetype = 5;
		if (!q_strcasecmp(val, "wipeout"))
			cl.modetype = 6;
		if (!q_strcasecmp(val, "freezetag"))
			cl.modetype = 7;
		if (!q_strcasecmp(val, "headhunters"))
			cl.modetype = 8;

		// woods lets detect the playmode of the server for hybrid/nq crx
		CL_UpdatePlaymodeFromServerinfo ();

		const char* val3;
		char buf8[4];
		val3 = Info_GetKey(cl.serverinfo, "sv_fullpitch", buf8, sizeof(buf8)); // woods #pqfullpitch
		if (val3 && val3[0] != '\0')
		{
			if (strcmp(val3, "0") == 0)
				cl.fullpitch = 0;
			else
				cl.fullpitch = 1;
		}
		else
			cl.fullpitch = 1;

		retry_counter = 0; // woods #ms

		if (sv_mapcrc.value && !sv.active) // woods #mapcrc -- skip CRC validation for listen servers
		{
			// Validate map CRC now that we're fully connected and have complete serverinfo
			char crc_quick_str[64], crc_full_str[64];
			Con_DPrintf("Starting two-stage map CRC validation after full connection...\n");
			
			qboolean has_quick = Info_GetKey(cl.serverinfo, "*mapcrc_quick", crc_quick_str, sizeof(crc_quick_str)) && *crc_quick_str;
			qboolean has_full = Info_GetKey(cl.serverinfo, "*mapcrc_full", crc_full_str, sizeof(crc_full_str)) && *crc_full_str;
			
			if (has_quick && has_full &&
				MapCRC_Parse (crc_quick_str, &cls.map_crc_quick_server) &&
				MapCRC_Parse (crc_full_str, &cls.map_crc_full_server))
			{
				Con_DPrintf("Server Quick CRC: %u, Full CRC: %u\n", cls.map_crc_quick_server, cls.map_crc_full_server);
				Con_DPrintf("Validating map: %s\n", cl.model_name[1]);
				
				// Validate map CRC - allow connection but track mismatch
				if (!CL_MapCRC_Validate(cl.worldmodel, cls.map_crc_quick_server, cls.map_crc_full_server))
				{
					// Set userinfo flag to indicate map mismatch
					Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*mapmismatch", "1");
					Con_Warning("Your map version differs from the server's version\n");
				}
				else
				{
					// Clear any previous mismatch flag
					Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*mapmismatch", "");
					Con_DPrintf("Map CRC validation passed - maps match\n");
				}
			}
			else
			{
				Con_DPrintf("Server did not provide complete CRC info (quick='%s', full='%s')\n", 
				          has_quick ? crc_quick_str : "(missing)", 
				          has_full ? crc_full_str : "(missing)");
				cls.map_crc_quick_server = 0;
				cls.map_crc_full_server = 0;
				// Clear mismatch flag when server doesn't provide complete CRC
				Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*mapmismatch", "");
			}
		}
		else if (sv_mapcrc.value)
		{
			Con_DPrintf("Skipping map CRC validation for listen server\n");
			cls.map_crc_quick_server = 0;
			cls.map_crc_full_server = 0;
			Info_SetKey(cls.userinfo, sizeof(cls.userinfo), "*mapmismatch", "");
		}

		if (cl_portpingprobe_pending_host[0])
		{
			if (NET_PortPingProbe_GetMode() == 1 &&
				NET_PortPingProbe_GetStatus() == PORTPINGPROBE_IDLE)
			{
				NET_PortPingProbe_Start(cl_portpingprobe_pending_host, true);
			}
			cl_portpingprobe_pending_host[0] = '\0';
		}

		break;
	}
}

/*
=====================
CL_NextDemo

Called to play the next demo in the demo loop
=====================
*/
void CL_NextDemo (void)
{
	char	demoname[MAX_DEMONAME];

	if (cls.demonum == -1)
		return;		// don't play demos

	if (!cls.demos[cls.demonum][0] || cls.demonum == MAX_DEMOS)
	{
		cls.demonum = 0;
		if (!cls.demos[cls.demonum][0])
		{
			Con_Printf ("No demos listed with startdemos\n");
			cls.demonum = -1;
			CL_Disconnect();
			return;
		}
	}

	SCR_BeginLoadingPlaque ();

	q_strlcpy (demoname, cls.demos[cls.demonum], sizeof(demoname));
	cls.demonum++;
	CL_PlayDemo (demoname, true);
}

/*
==============
CL_PrintEntities_f
==============
*/
void CL_PrintEntities_f (void)
{
	entity_t	*ent;
	int			i;

	if (cls.state != ca_connected)
		return;

	for (i=0,ent=cl.entities ; i<cl.num_entities ; i++,ent++)
	{
		Con_Printf ("%3i:",i);
		if (!ent->model)
		{
			Con_Printf ("EMPTY\n");
			continue;
		}
		Con_Printf ("%s:%2i  (%5.1f,%5.1f,%5.1f) [%5.1f %5.1f %5.1f]\n"
		,ent->model->name,ent->frame, ent->origin[0], ent->origin[1], ent->origin[2], ent->angles[0], ent->angles[1], ent->angles[2]);
	}
}

/*
===============
CL_AllocDlight

===============
*/
static dlight_t *CL_InitDlight (dlight_t *dl, int key)
{
	memset (dl, 0, sizeof(*dl));
	dl->key = key;
	dl->style = -1;
	dl->color[0] = dl->color[1] = dl->color[2] = 1;
	dl->spawn = cl.mtime[0] - 0.001; // woods (iw) #democontrols
	return dl;
}

static qboolean CL_DlightExpired (const dlight_t *dl)
{
	return dl->map_intensity > 0 || dl->die < cl.time || (dl->spawn > cl.time && cl.protocol_pext2 && cls.demoplayback);
}

dlight_t *CL_AllocDlight (int key)
{
	int i;

	if (key)
		for (i = 0; i < MAX_DLIGHTS; i++)
			if (cl_dlights[i].key == key)
				return CL_InitDlight (&cl_dlights[i], key);

	for (i = 0; i < MAX_DLIGHTS; i++)
		if (CL_DlightExpired (&cl_dlights[i]))
			return CL_InitDlight (&cl_dlights[i], key);

	return CL_InitDlight (&cl_dlights[0], key);
}

dlight_t *CL_AllocStaticDlight (void)
{
	int i;

	// Slot zero is the dynamic light fallback when the pool is full.
	for (i = MAX_DLIGHTS - 1; i > 0; i--)
		if (!cl_dlights[i].radius || CL_DlightExpired (&cl_dlights[i]))
			return CL_InitDlight (&cl_dlights[i], 0);

	return NULL;
}


/*
===============
CL_DecayLights

===============
*/
void CL_DecayLights (void)
{
	int			i;
	dlight_t	*dl;
	float		time;

	time = cl.time - cl.oldtime;
	if (time < 0)
		return;

	dl = cl_dlights;
	for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
	{
		if (dl->die < cl.time) // match FTE: expired lights lose their radius, so a stale slot can never relight surfaces
		{
			dl->radius = 0;
			continue;
		}
		if ((dl->spawn > cl.mtime[0] && cls.demoplayback) || !dl->radius) // woods (iw) #democontrols
			continue;

		dl->radius -= time*dl->decay;
		if (dl->radius < 0)
			dl->radius = 0;

		dl->color[0] -= time*dl->channelfade[0];
		dl->color[1] -= time*dl->channelfade[1];
		dl->color[2] -= time*dl->channelfade[2];
		if (dl->color[0] < 0)
			dl->color[0] = 0;
		if (dl->color[1] < 0)
			dl->color[1] = 0;
		if (dl->color[2] < 0)
			dl->color[2] = 0;
	}
}


/*
===============
CL_LerpPoint

Determines the fraction between the last two messages that the objects
should be put at.
===============
*/
float	CL_LerpPoint (void)
{
	float	f, frac;

	f = cl.mtime[0] - cl.mtime[1];

	if (!f || cls.timedemo || (sv.active && !host_netinterval))
	{
		cl.time = cl.mtime[0];
		return 1;
	}

	if (f > 0.1) // dropped packet, or start of demo
	{
		cl.mtime[1] = cl.mtime[0] - 0.1;
		f = 0.1;
	}

	frac = (cl.time - cl.mtime[1]) / f;

	if (frac < 0)
	{
		if (frac < -0.01)
		{
		cl.time = cl.mtime[1];
		frac = 0;
		}
	}
	else if (frac > 1)
	{
		if (frac > 1.01)
		{
			if (netdiag_active) // woods #netgraph -- ran past the newest snapshot
				NetDiag_Starved ();
			cl.time = cl.mtime[0];
			frac = 1;
		}
	}

	//johnfitz -- better nolerp behavior
	if (cl_nolerp.value)
		return 1;
	//johnfitz

	return frac;
}

static qboolean CL_LerpEntity(entity_t *ent, vec3_t org, vec3_t ang, float frac, qboolean *predicted)
{
	float f, d;
	int j;
	vec3_t delta;
	qboolean teleported = false;

	if (ent->netstate.pmovetype && ent-cl.entities==cl.viewentity && qcvm->worldmodel && !cl_nopred.value && cls.signon == SIGNONS && cl.stats[STAT_HEALTH] > 0 && cl.ackedmovemessages > 0)
	{	//note: V_CalcRefdef will copy from cl.entities[viewent] to get its origin, so doing it here is the proper place anyway.
		if (!prediction_msg_shown && !cls.demoplayback) // woods #prednotify
		{
			prediction_msg_shown = true;
			Con_Printf("Server movement prediction enabled\n");
		}

		static struct
		{
			int seq;
			float waterjumptime;
		} propagate[countof(cl.movecmds)];
		vec3_t bounds[2];

//		memset(&pmove, 0xff, sizeof(pmove));
#ifdef VALGRIND_MAKE_MEM_UNDEFINED
		VALGRIND_MAKE_MEM_UNDEFINED(&pmove, sizeof(pmove));
#endif
		PMCL_SetMoveVars();

		PMCL_PlayerBounds(ent->netstate.solidsize, pmove.player_mins, pmove.player_maxs);
		pmove.safeorigin_known = false;
		VectorCopy(ent->msg_origins[0], pmove.origin);
		for (j = 0; j < 3; j++)
		{
			pmove.velocity[j] = ent->netstate.velocity[j]*1.0/8;
			bounds[0][j] = pmove.origin[j] + pmove.player_mins[j] - 256;
			bounds[1][j] = pmove.origin[j] + pmove.player_maxs[j] + 256;
		}
		VectorClear(pmove.gravitydir);

		pmove.waterjumptime = 0;	//restored from per-command propagation below when available
		pmove.jump_held = !!(ent->netstate.pmovetype&0x40);
		pmove.onladder = false;//!!(fl&PMF_LADDER);
		pmove.jump_secs = 0;	//has been 0 since Z_EXT_PM_TYPE instead of imposing a delay on rejumps.
		pmove.onground = !!(ent->netstate.pmovetype&0x80); //in case we're using pm_pground

		switch(ent->netstate.pmovetype&63)
		{
		case MOVETYPE_WALK:		pmove.pm_type = PM_NORMAL;		break;
		case MOVETYPE_TOSS:		//pmove.pm_type = PM_DEAD;		break;
		case MOVETYPE_BOUNCE:	pmove.pm_type = PM_DEAD;		break;
		case MOVETYPE_FLY:		pmove.pm_type = PM_FLY;			break;
		case MOVETYPE_NOCLIP:	pmove.pm_type = PM_SPECTATOR;	break;

		case MOVETYPE_NONE:
		case MOVETYPE_STEP:
		case MOVETYPE_PUSH:
		case MOVETYPE_FLYMISSILE:
		case MOVETYPE_EXT_BOUNCEMISSILE:
		case MOVETYPE_EXT_FOLLOW:
		default:				pmove.pm_type = PM_NONE;		break;
		}

		pmove.skipent = -(int)(ent-cl.entities);
		World_AddEntsToPmove(NULL, bounds);

		{
			int minseq = cl.movemessages - (int)countof(cl.movecmds);
			if (minseq < 0)
				minseq = 0;
			j = cl.ackedmovemessages + 1;
			if (j < minseq)
				j = minseq;	//don't corrupt things, lost is lost.
		}

		if (propagate[j & MOVECMDS_MASK].seq == j)
		{	//some things can only be known thanks to propagation.
			pmove.waterjumptime = propagate[j & MOVECMDS_MASK].waterjumptime;
		}
//		else	 Con_Printf("propagation not available\n");	//just do without

		for (; j < cl.movemessages; j++)
		{
			pmove.cmd = cl.movecmds[j & MOVECMDS_MASK];
			PM_PlayerMove(1);

			propagate[(j + 1) & MOVECMDS_MASK].seq = j + 1;
			propagate[(j + 1) & MOVECMDS_MASK].waterjumptime = pmove.waterjumptime;
		}

		//and run the partial too, to keep things smooth
		pmove.cmd = cl.pendingcmd;
		VectorCopy (cl.viewangles, pmove.cmd.viewangles);
		PM_PlayerMove(1);

		VectorCopy (pmove.origin, org);
		VectorCopy (pmove.cmd.viewangles, ang);
		ang[0] *= -1.0/3;	//FIXME: STUPID STUPID BUG

		//for bob+calcrefdef stuff, mostly.
		VectorCopy (pmove.velocity, cl.velocity);
		cl.onground = pmove.onground;
		cl.inwater = pmove.waterlevel>=2;

		// Stair smoothing is applied after relinking so temp entities share cl.crouch.
		//FIXME: add error correction

		if (predicted)
			*predicted = true;
		return true;	//if we're predicting, don't let its old position linger as interpolation. should be less laggy that way, or something.
	}

	//figure out the pos+angles of the parent
	if (ent->forcelink)
	{	// the entity was not updated in the last message
		// so move to the final spot
		VectorCopy (ent->msg_origins[0], org);
		VectorCopy (ent->msg_angles[0], ang);
	}
	else
	{	// if the delta is large, assume a teleport and don't lerp
		f = frac;
		for (j=0 ; j<3 ; j++)
		{
			delta[j] = ent->msg_origins[0][j] - ent->msg_origins[1][j];
			if (delta[j] > 100 || delta[j] < -100)
			{
				f = 1;		// assume a teleportation, not a motion
				teleported = true;	//johnfitz -- don't lerp teleports
			}
		}

		//johnfitz -- don't cl_lerp entities that will be r_lerped
		if (r_lerpmove.value && (ent->lerpflags & LERP_MOVESTEP))
			f = 1;
		//johnfitz

	// interpolate the origin and angles
		for (j=0 ; j<3 ; j++)
		{
			org[j] = ent->msg_origins[1][j] + f*delta[j];

			d = ent->msg_angles[0][j] - ent->msg_angles[1][j];
			if (d > 180)
				d -= 360;
			else if (d < -180)
				d += 360;
			ang[j] = ent->msg_angles[1][j] + f*d;
		}
	}
	return teleported;
}

static qboolean CL_AttachEntity(entity_t *ent, float frac)
{
	unsigned int parentnum = ent->netstate.tagentity;
	int tag = ent->netstate.tagindex;
	float local[3][4], parentmatrix[3][4], tagmatrix[3][4], combined[3][4];
	vec3_t origin, angles, forward, up;
	int depth, i;
	qboolean aliaspitch = ent->model && ent->model->type == mod_alias;

	R_EntityTransformMatrix (ent->origin, ent->angles, aliaspitch, 1, local);
	for (depth = 0; parentnum; depth++)
	{
		entity_t *parent;
		if (depth == MAX_ATTACHMENT_DEPTH || parentnum >= (unsigned int)cl.num_entities)
			return false;
		parent = &cl.entities[parentnum];
		if (!parent->model || parent->msgtime != cl.mtime[0])
			return false;

		// Read local snapshots even if this parent has already been attached.
		CL_LerpEntity (parent, origin, angles, frac, NULL);
		R_EntityTransformMatrix (origin, angles, parent->model->type == mod_alias, 1, parentmatrix);
		if (R_GetAliasTag (parent, tag, tagmatrix))
		{
			R_ConcatTransforms (tagmatrix, local, combined);
			memcpy (local, combined, sizeof(local));
		}
		R_ConcatTransforms (parentmatrix, local, combined);
		memcpy (local, combined, sizeof(local));

		if (parentnum == cl.viewentity)
			ent->eflags |= EFLAGS_EXTERIORMODEL;
		ent->eflags |= parent->netstate.eflags & (EFLAGS_VIEWMODEL | EFLAGS_EXTERIORMODEL);
		parentnum = parent->netstate.tagentity;
		tag = parent->netstate.tagindex;
	}

	for (i = 0; i < 3; i++)
	{
		ent->origin[i] = local[i][3];
		forward[i] = local[i][0];
		up[i] = local[i][2];
	}
	VectorAngles (forward, up, ent->angles);
	if (aliaspitch)
		ent->angles[PITCH] = -ent->angles[PITCH];
	return true;
}

/*
===============
CL_ResetTrail - woods (ironwail) #pemission
===============
*/
static void CL_ResetTrail(entity_t* ent)
{
	ent->traildelay = 1.f / 72.f;
	VectorCopy(ent->origin, ent->trailorg);
}

/*
===============
CL_EntitySnappedOrStepJumped

True when the entity's origin jumps this frame rather than moving: the parser
snapped it, or a movestep update (forcelink, so never teleport-checked by
CL_LerpEntity) moved it farther than a lerp would cover.
===============
*/
static qboolean CL_EntitySnappedOrStepJumped(const entity_t* ent)
{
	int j;

	if (ent->snapped)
		return true;
	if (!ent->forcelink || !(ent->lerpflags & LERP_MOVESTEP))
		return false;
	for (j = 0; j < 3; j++)
		if (fabsf(ent->msg_origins[0][j] - ent->msg_origins[1][j]) > 100)	// same threshold as CL_LerpEntity
			return true;
	return false;
}

/*
===============
CL_OnPlatform

Whether the view player stands on this brush entity. Servers send onground but
not groundentity, so check the standing hull at the latest snapshot, where the
order entities interpolate in doesn't matter. From vkQuake 0271936.
===============
*/
static qboolean CL_OnPlatform (const entity_t *player, const entity_t *ent)
{
	const float	tolerance = 0.25f;	// both origins can be rounded to eighths independently
	qmodel_t	*model = ent->model;
	hull_t		*hull;
	vec3_t		start, end;
	trace_t		trace;
	int			i;

	if (model->type != mod_brush || model->needload || ent->netstate.tagentity ||
		ent->msg_angles[0][0] || ent->msg_angles[0][1] || ent->msg_angles[0][2])
		return false;
	hull = &model->hulls[1];
	if (!hull->clipnodes)
		return false;

	VectorSubtract (player->msg_origins[0], ent->msg_origins[0], start);
	VectorCopy (start, end);
	start[2] += tolerance;
	end[2] -= tolerance;
	for (i = 0; i < 3; i++)
		if (start[i] + hull->clip_maxs[i] < model->mins[i] || end[i] + hull->clip_mins[i] > model->maxs[i])
			return false;

	memset (&trace, 0, sizeof(trace));
	trace.fraction = 1;
	trace.allsolid = true;
	SV_RecursiveHullCheck (hull, start, end, &trace, CONTENTMASK_ANYSOLID);
	return !trace.startsolid && trace.fraction < 1 && trace.plane.normal[2] > 0.7f;
}

/*
===============
CL_RocketTrail - woods (ironwail) #pemission
Rate-limiting wrapper over R_RocketTrail
===============
*/
static qboolean CL_RocketTrail(entity_t* ent, int type)
{
	ent->traildelay -= cl.time - cl.oldtime;
	if (ent->traildelay > 0.f)
		return true;
	R_RocketTrail(ent->trailorg, ent->origin, type);
	CL_ResetTrail(ent);
	return true;
}


/* --------------------------------------------------*/
/*    Client-side coloured player glows -- woods     */
/* --------------------------------------------------*/

/* Match dlight key (full entnum or low 8 bits — supports common forks) */
static qboolean CPG_KeyMatch(int k, int entnum)
{
	return (k == entnum) || (k == (entnum & 0xFF));
}

/* Kill any active dlights tied to entnum */
static void CPG_KillDlights(int entnum)
{
	for (int i = 0; i < MAX_DLIGHTS; ++i) {
		dlight_t* dl = &cl_dlights[i];
		if (!dl->die || dl->die <= cl.time) continue;
		if (CPG_KeyMatch(dl->key, entnum)) {
			dl->die = cl.time;
			dl->radius = 0;
		}
	}
}

/* Retint active dlights tied to entnum (RGB 0..1) */
static void CPG_TintDlights(int entnum, float r, float g, float b)
{
	for (int i = 0; i < MAX_DLIGHTS; ++i) {
		dlight_t* dl = &cl_dlights[i];
		if (!dl->die || dl->die <= cl.time) continue;
		if (CPG_KeyMatch(dl->key, entnum)) {
			dl->color[0] = r;
			dl->color[1] = g;
			dl->color[2] = b;
		}
	}
}

/*
	Apply local-player powerup tinting.
	Call once per frame *before* EF_DIMLIGHT dlights are spawned if possible.
*/
static void CL_ClientsidePowerupColor(entity_t* ent, int entnum)
{
	if (!r_coloredpowerupglow.value)
		return;

	if (cl.gametype == GAME_DEATHMATCH || cl.maxclients > 1)
		return;

	const qboolean is_local = (entnum == cl.viewentity);

	/* Non-local ents: only known player models */
	if (!is_local) {
		if (!ent->model || !ent->model->name[0]) return;
		if (strcmp(ent->model->name, "progs/player.mdl"))
			return;
	}

	/* Snapshot local inventory */
	const int items = cl.items;
	const qboolean have_quad = (items & IT_QUAD) != 0;
	const qboolean have_pent = (items & IT_INVULNERABILITY) != 0;
	const qboolean have_ring = (items & IT_INVISIBILITY) != 0;

	/* No powerups → no glow */
	if (!have_quad && !have_pent && !have_ring) {
		ent->effects &= ~(EF_DIMLIGHT | EF_RED | EF_BLUE);
		CPG_KillDlights(entnum);
		return;
	}

	/* Ring only → no glow */
	if (have_ring && !have_quad && !have_pent) {
		ent->effects &= ~(EF_DIMLIGHT | EF_RED | EF_BLUE);
		CPG_KillDlights(entnum);
		return;
	}

	/* Quad and/or Pent (Ring may also be present) */
	if (!(ent->effects & EF_DIMLIGHT))
		ent->effects |= EF_DIMLIGHT;

	ent->effects &= ~(EF_RED | EF_BLUE);

	if (have_quad && have_pent) {
		ent->effects |= (EF_RED | EF_BLUE);    /* purple */
		CPG_TintDlights(entnum, 1, 0, 1);
	}
	else if (have_quad) {
		ent->effects |= EF_BLUE;               /* blue */
		CPG_TintDlights(entnum, 0, 0, 1);
	}
	else { /* have_pent */
		ent->effects |= EF_RED;                /* red */
		CPG_TintDlights(entnum, 1, 0, 0);
	}
}

/* ------------------------------------------------------*/
/*    woods #demoeyes show player model for eyes entity  */
/* ------------------------------------------------------*/

#define DEMOEYES_ANIM_FPS        10.0f
#define DEMOEYES_SOURCE_MODEL    "progs/eyes.mdl"
#define DEMOEYES_PLAYER_MODEL    "progs/player.mdl"

/* Player model animation frames (from player.qc) */
#define DEMOEYES_AXRUN_FIRST     0
#define DEMOEYES_AXRUN_COUNT     6
#define DEMOEYES_ROCKRUN_FIRST   6
#define DEMOEYES_ROCKRUN_COUNT   6
#define DEMOEYES_STAND_FIRST     12
#define DEMOEYES_STAND_COUNT     5
#define DEMOEYES_AXSTND_FIRST    17
#define DEMOEYES_AXSTND_COUNT    12
#define DEMOEYES_AXPAIN_FIRST    29
#define DEMOEYES_AXPAIN_COUNT    6
#define DEMOEYES_PAIN_FIRST      35
#define DEMOEYES_PAIN_COUNT      6
#define DEMOEYES_NAILATT_FIRST   103
#define DEMOEYES_NAILATT_COUNT   2
#define DEMOEYES_LIGHT_FIRST     105
#define DEMOEYES_LIGHT_COUNT     2
#define DEMOEYES_ROCKATT_FIRST   107
#define DEMOEYES_ROCKATT_COUNT   6
#define DEMOEYES_SHOTATT_FIRST   113
#define DEMOEYES_SHOTATT_COUNT   6
#define DEMOEYES_AXATT_FIRST     119
#define DEMOEYES_AXATT_COUNT     6

/* Animation state for viewentity */
typedef enum {
	DEMOEYES_ANIM_NONE = 0,
	DEMOEYES_ANIM_ATTACK,
	DEMOEYES_ANIM_PAIN
} demoeyes_anim_type_t;

static struct {
	demoeyes_anim_type_t type;
	double start_time;
	int last_health;
	int first_frame;
	int frame_count;
	qmodel_t *cached_player_model;
} cl_demoeyes_state = {DEMOEYES_ANIM_NONE, 0.0, -1, 0, 0, NULL};

static qmodel_t *CL_DemoEyesFindPlayerModel(void)
{
	if (cl_demoeyes_state.cached_player_model && 
	    cl_demoeyes_state.cached_player_model->name[0] &&
	    !strcmp(cl_demoeyes_state.cached_player_model->name, DEMOEYES_PLAYER_MODEL))
		return cl_demoeyes_state.cached_player_model;

	for (int i = 0; i < MAX_MODELS; ++i) {
		qmodel_t *candidate = cl.model_precache[i];
		if (!candidate || !candidate->name[0])
			continue;
		if (!strcmp(candidate->name, DEMOEYES_PLAYER_MODEL)) {
			cl_demoeyes_state.cached_player_model = candidate;
			return candidate;
		}
	}

	return NULL;
}

static qboolean CL_DemoEyesIsObserving(void)
{
	if (cl.realviewentity < 1 || cl.realviewentity > cl.maxclients)
		return false;
	
	char buf1[32], buf2[32];
	const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
	const char *obs = Info_GetKey(userinfo, "observer", buf1, sizeof(buf1));
	const char *star_obs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));
	
	if (!strcmp(obs, "eyecam") || !strcmp(obs, "chase") || !strcmp(obs, "fly") || !strcmp(obs, "walk") ||
	    !strcmp(star_obs, "eyecam") || !strcmp(star_obs, "chase") || !strcmp(star_obs, "fly") || !strcmp(star_obs, "walk"))
		return true;
	
	return false;
}

static qboolean CL_DemoEyesIsAxe(qmodel_t *weapon_model)
{
	return (weapon_model && weapon_model->name[0] && 
	        !strcmp(weapon_model->name, "progs/v_axe.mdl"));
}

static void CL_DemoEyesGetAttackAnim(qmodel_t *weapon_model, int *first, int *count)
{
	if (!weapon_model || !weapon_model->name[0]) {
		*first = DEMOEYES_ROCKATT_FIRST;
		*count = DEMOEYES_ROCKATT_COUNT;
		return;
	}
	
	if (!strcmp(weapon_model->name, "progs/v_axe.mdl")) {
		*first = DEMOEYES_AXATT_FIRST; *count = DEMOEYES_AXATT_COUNT;
	}
	else if (!strcmp(weapon_model->name, "progs/v_shot.mdl") || 
	         !strcmp(weapon_model->name, "progs/v_shot2.mdl")) {
		*first = DEMOEYES_SHOTATT_FIRST; *count = DEMOEYES_SHOTATT_COUNT;
	}
	else if (!strcmp(weapon_model->name, "progs/v_nail.mdl") || 
	         !strcmp(weapon_model->name, "progs/v_nail2.mdl")) {
		*first = DEMOEYES_NAILATT_FIRST; *count = DEMOEYES_NAILATT_COUNT;
	}
	else if (!strcmp(weapon_model->name, "progs/v_rock.mdl") || 
	         !strcmp(weapon_model->name, "progs/v_rock2.mdl")) {
		*first = DEMOEYES_ROCKATT_FIRST; *count = DEMOEYES_ROCKATT_COUNT;
	}
	else if (!strcmp(weapon_model->name, "progs/v_light.mdl")) {
		*first = DEMOEYES_LIGHT_FIRST; *count = DEMOEYES_LIGHT_COUNT;
	}
	else {
		*first = DEMOEYES_ROCKATT_FIRST; *count = DEMOEYES_ROCKATT_COUNT;
	}
}

static void CL_DemoEyesMaybeAnimate(entity_t *ent, int entnum)
{
	const float alpha_value = cl_demoeyes.value;
	qmodel_t *current_model;

	if (alpha_value <= 0.0f)
		return;

	current_model = ent->model;
	if (!current_model || !current_model->name[0])
		return;
	
	if (strcmp(current_model->name, DEMOEYES_SOURCE_MODEL) != 0)
		return;
	
	if (!cls.demoplayback && !CL_DemoEyesIsObserving())
		return;

	qmodel_t *player_model = CL_DemoEyesFindPlayerModel();
	if (!player_model)
		return;

	ent->model = player_model;
	float clamped_alpha = (alpha_value > 1.0f) ? 1.0f : alpha_value;
	ent->alpha = ENTALPHA_ENCODE(clamped_alpha);

	double now = cl.time;
	int cycle = (int)(now * DEMOEYES_ANIM_FPS);
	if (cycle < 0) cycle = 0;
	
	/* Get weapon model for viewentity */
	qmodel_t *weapon_model = NULL;
	qboolean is_axe = false;
	if (entnum == cl.viewentity) {
		int weapon_index = cl.stats[STAT_WEAPON];
		if (weapon_index > 0 && weapon_index < MAX_MODELS)
			weapon_model = cl.model_precache[weapon_index];
		is_axe = CL_DemoEyesIsAxe(weapon_model);
		
		/* Check for attack animation trigger */
		if (cl.stats[STAT_WEAPONFRAME] != 0) {
			if (cl_demoeyes_state.type != DEMOEYES_ANIM_ATTACK) {
				cl_demoeyes_state.type = DEMOEYES_ANIM_ATTACK;
				cl_demoeyes_state.start_time = now;
				CL_DemoEyesGetAttackAnim(weapon_model, 
					&cl_demoeyes_state.first_frame, &cl_demoeyes_state.frame_count);
			}
		}
		
		/* Check for pain animation trigger (health dropped by 5+) */
		int health = cl.stats[STAT_HEALTH];
		if (cl_demoeyes_state.last_health >= 0 && 
		    health <= cl_demoeyes_state.last_health - 5 &&
		    cl_demoeyes_state.type != DEMOEYES_ANIM_PAIN) {
			cl_demoeyes_state.type = DEMOEYES_ANIM_PAIN;
			cl_demoeyes_state.start_time = now;
			cl_demoeyes_state.first_frame = is_axe ? DEMOEYES_AXPAIN_FIRST : DEMOEYES_PAIN_FIRST;
			cl_demoeyes_state.frame_count = is_axe ? DEMOEYES_AXPAIN_COUNT : DEMOEYES_PAIN_COUNT;
		}
		cl_demoeyes_state.last_health = health;
		
		/* Check if current animation has finished */
		if (cl_demoeyes_state.type != DEMOEYES_ANIM_NONE) {
			int elapsed_frames = (int)((now - cl_demoeyes_state.start_time) * DEMOEYES_ANIM_FPS) + 1;
			if (elapsed_frames > cl_demoeyes_state.frame_count) {
				cl_demoeyes_state.type = DEMOEYES_ANIM_NONE;
				cl_demoeyes_state.start_time = now;
				
				/* Restart attack if still firing */
				if (cl.stats[STAT_WEAPONFRAME] != 0) {
					cl_demoeyes_state.type = DEMOEYES_ANIM_ATTACK;
					CL_DemoEyesGetAttackAnim(weapon_model,
						&cl_demoeyes_state.first_frame, &cl_demoeyes_state.frame_count);
				}
			}
		}
		
		/* Play current animation */
		if (cl_demoeyes_state.type != DEMOEYES_ANIM_NONE) {
			int frame_num = (int)((now - cl_demoeyes_state.start_time) * DEMOEYES_ANIM_FPS);
			if (frame_num >= cl_demoeyes_state.frame_count)
				frame_num = cl_demoeyes_state.frame_count - 1;
			if (frame_num < 0) frame_num = 0;
			ent->frame = cl_demoeyes_state.first_frame + frame_num;
			return;
		}
	}
	
	/* Default: run/stand animation based on speed */
	float speed = 0.0f;
	int playernum = entnum - 1;
	if (playernum >= 0 && playernum < cl.maxclients && 
	    cl.scores[playernum].tinfo.time > cl.time) {
		speed = cl.scores[playernum].tinfo.speed;
	}
	else {
		vec3_t move;
		VectorSubtract(ent->origin, ent->msg_origins[1], move);
		speed = sqrt(move[0]*move[0] + move[1]*move[1]) / host_frametime;
	}
	
	if (speed > 20.0f) {
		int first = is_axe ? DEMOEYES_AXRUN_FIRST : DEMOEYES_ROCKRUN_FIRST;
		int count = is_axe ? DEMOEYES_AXRUN_COUNT : DEMOEYES_ROCKRUN_COUNT;
		ent->frame = first + (cycle % count);
	}
	else {
		int first = is_axe ? DEMOEYES_AXSTND_FIRST : DEMOEYES_STAND_FIRST;
		int count = is_axe ? DEMOEYES_AXSTND_COUNT : DEMOEYES_STAND_COUNT;
		ent->frame = first + (cycle % count);
	}
}

enum
{
	CTFPUB_FLAG_RED_SKIN = 0,
	CTFPUB_FLAG_BLUE_SKIN = 1
};

static qboolean CL_CTFPugModelSwapActive (void)
{
	static int cached_frame = -1;
	static qboolean cached_pug = false;

	if (!cl_ctf_pub_modelswap.value)
		return false;
	if (!cl.serverinfo[0])
		return false;
	if (r_framecount <= 0 || cached_frame != r_framecount)
	{
		cached_pug = CL_ServerinfoIsCTFPug ();
		cached_frame = r_framecount;
	}
	return cached_pug;
}

static qmodel_t *CL_CTFPugPrecacheModel (int precache)
{
	if (!CL_CTFPugModelSwapActive())
		return NULL;

	if (precache <= 0 || precache >= MAX_MODELS)
		return NULL;

	return cl.model_precache[precache];
}

static qboolean CL_CTFPugIsSilverKeyModel (qmodel_t *model)
{
	return (model && model->name[0] &&
		(!strcmp(model->name, "progs/w_s_key.mdl") ||
		 !strcmp(model->name, "progs/m_s_key.mdl") ||
		 !strcmp(model->name, "progs/b_s_key.mdl")));
}

static qboolean CL_CTFPugIsGoldKeyModel (qmodel_t *model)
{
	return (model && model->name[0] &&
		(!strcmp(model->name, "progs/w_g_key.mdl") ||
		 !strcmp(model->name, "progs/m_g_key.mdl") ||
		 !strcmp(model->name, "progs/b_g_key.mdl")));
}

static qmodel_t *CL_CTFPugTranslateModelAndSkin (qmodel_t *model, int *skinnum)
{
	// every swap below needs an active CTF pub swap (via CL_CTFPugPrecacheModel);
	// test it before the name compares, which run per entity per frame
	if (!model || !model->name[0] || !CL_CTFPugModelSwapActive ())
		return model;

	if (!strcmp(model->name, "progs/v_spike.mdl"))
	{
		qmodel_t *star_model = CL_CTFPugPrecacheModel (ctfpubhookprecache);
		if (star_model)
			return star_model;
	}
	else if (!strcmp(model->name, "progs/s_spike.mdl"))
	{
		qmodel_t *chain_model = CL_CTFPugPrecacheModel (ctfpubhookchainprecache);
		if (chain_model)
			return chain_model;
	}
	else if (!strcmp(model->name, "progs/v_axe.mdl"))
	{
		qmodel_t *weapon_model = CL_CTFPugPrecacheModel (ctfpubhookweaponprecache);
		if (weapon_model)
			return weapon_model;
	}
	else if (CL_CTFPugIsSilverKeyModel(model))
	{
		qmodel_t *flag_model = CL_CTFPugPrecacheModel (ctfpubflagprecache);
		if (flag_model)
		{
			if (skinnum)
				*skinnum = CTFPUB_FLAG_BLUE_SKIN;
			return flag_model;
		}
	}
	else if (CL_CTFPugIsGoldKeyModel(model))
	{
		qmodel_t *flag_model = CL_CTFPugPrecacheModel (ctfpubflagprecache);
		if (flag_model)
		{
			if (skinnum)
				*skinnum = CTFPUB_FLAG_RED_SKIN;
			return flag_model;
		}
	}

	return model;
}

qmodel_t *CL_CTFPugTranslateModel (qmodel_t *model)
{
	return CL_CTFPugTranslateModelAndSkin (model, NULL);
}

static qboolean CL_CTFPugModelIsSwapTargetForSource (qmodel_t *source_model, qmodel_t *current_model)
{
	if (!source_model || !current_model || !source_model->name[0] || !current_model->name[0])
		return false;

	if (!strcmp(source_model->name, "progs/v_spike.mdl"))
		return !strcmp(current_model->name, "progs/star.mdl");
	if (!strcmp(source_model->name, "progs/s_spike.mdl"))
		return !strcmp(current_model->name, "progs/bit.mdl");
	if (!strcmp(source_model->name, "progs/v_axe.mdl"))
		return !strcmp(current_model->name, "progs/v_star.mdl");
	if (CL_CTFPugIsSilverKeyModel(source_model) || CL_CTFPugIsGoldKeyModel(source_model))
		return !strcmp(current_model->name, "progs/flag.mdl");

	return false;
}

qboolean CL_CTFPugSwapMayRun (void)
{
	return CL_CTFPugModelSwapActive () || cl_ctfpug_any_swapped;
}

qboolean CL_CTFPugSwapEntityModel (entity_t *ent)
{
	qmodel_t *base_model;
	qmodel_t *translated_model;
	int base_skin;
	int translated_skin;

	if (!ent->model)
		return false;
	if (!CL_CTFPugModelSwapActive () && !cl_ctfpug_any_swapped)
		return false;

	base_model = ent->model;
	base_skin = ent->skinnum;
	if (ent->netstate.modelindex > 0 && ent->netstate.modelindex < MAX_MODELS &&
		cl.model_precache[ent->netstate.modelindex])
	{
		base_model = cl.model_precache[ent->netstate.modelindex];
		base_skin = ent->netstate.skin;
	}

	translated_skin = base_skin;
	translated_model = CL_CTFPugTranslateModelAndSkin (base_model, &translated_skin);
	if (translated_model != base_model)
	{
		qboolean changed = (ent->model != translated_model || ent->skinnum != translated_skin);

		cl_ctfpug_any_swapped = true;
		ent->model = translated_model;
		ent->skinnum = translated_skin;

		if (!strcmp(ent->model->name, "progs/flag.mdl"))
		{
			ent->syncbase = 0;
			ent->effects |= EF_NOSHADOW;
			ent->lerpflags |= LERP_RESETANIM;
		}

		return changed;
	}

	if (base_model != ent->model && CL_CTFPugModelIsSwapTargetForSource(base_model, ent->model))
	{
		ent->model = base_model;
		ent->skinnum = base_skin;
		if (!(ent->netstate.effects & EF_NOSHADOW))
			ent->effects &= ~EF_NOSHADOW;
		return true;
	}

	return false;
}

static int CL_EntityModelFlags (const entity_t *ent)
{
	int modelflags;

	if (!ent)
		return 0;

	modelflags = (ent->effects >> 24) & 0xff;
	if (ent->model && !(ent->effects & EF_NOMODELFLAGS))
		modelflags |= ent->model->flags;

	return modelflags;
}

static qboolean CL_IsSinglePlayerCTFFallbackStaticModel (const entity_t *ent)
{
	const char *name;

	if (!ent || !ent->model || !ent->model->name[0])
		return false;

	name = ent->model->name;
	return (!strcmp(name, "progs/flag.mdl") ||
		!strcmp(name, "progs/ctfmodel.mdl") ||
		!strcmp(name, "progs/flag2.mdl") ||
		!strcmp(name, "progs/flag3.mdl") ||
		!strcmp(name, "progs/w_s_key.mdl") ||
		!strcmp(name, "progs/w_g_key.mdl") ||
		!strcmp(name, "progs/m_s_key.mdl") ||
		!strcmp(name, "progs/m_g_key.mdl") ||
		!strcmp(name, "progs/b_s_key.mdl") ||
		!strcmp(name, "progs/b_g_key.mdl"));
}

qboolean CL_ViewingQ3ItemBobbingItem (void)
{
	int i;

	if (cls.state != ca_connected || cls.signon != SIGNONS || !cl.worldmodel || !r_drawentities.value)
		return false;

	for (i = 0; i < cl_numvisedicts; i++)
	{
		entity_t *ent = cl_visedicts[i];

		if (!ent || !ent->model || ent->model->needload)
			continue;
		if (ent->eflags & EFLAGS_EXTERIORMODEL)
			continue;
		if (!(CL_EntityModelFlags (ent) & EF_ROTATE))
			continue;
		if (R_CullModelForEntity (ent))
			continue;

		return true;
	}

	return false;
}

/*
===============
CL_RelinkEntities
===============
*/
#define CL_CTF_FALLBACK_STATIC_DLIGHT_Z 24.f
#define CL_CTF_FALLBACK_STATIC_DLIGHT_RADIUS 256.f
#define CL_QEX_CANDLELIGHT_RADIUS 108.f

static void CL_AddSinglePlayerCTFFallbackStaticLights (void)
{
	entity_t	*ent;
	dlight_t	*dl;
	unsigned int	effects;
	int		i;

	if (cl.maxclients != 1)
		return;

	// Static entities do not pass through the normal per-entity effect light path.
	for (i = 0; i < cl.num_statics; i++)
	{
		ent = cl.static_entities[i].ent;
		if (!ent || !ent->model)
			continue;

		effects = ent->baseline.effects & (EF_RED | EF_GREEN | EF_BLUE);
		if (!effects)
		{
			if (ent->baseline.colormap == STATIC_COLORMAP_CTF_RED)
			{
				if (CL_IsSinglePlayerCTFFallbackStaticModel (ent))
					effects = EF_RED;
			}
			else if (ent->baseline.colormap == STATIC_COLORMAP_CTF_BLUE)
			{
				if (CL_IsSinglePlayerCTFFallbackStaticModel (ent))
					effects = EF_BLUE;
			}
		}
		if (!effects)
			continue;

		dl = CL_AllocDlight (-(MAX_EDICTS + i + 1));
		VectorCopy (ent->origin, dl->origin);
		dl->origin[2] += CL_CTF_FALLBACK_STATIC_DLIGHT_Z;
		dl->radius = CL_CTF_FALLBACK_STATIC_DLIGHT_RADIUS;
		dl->die = cl.time + 0.1;
		if (r_coloredpowerupglow.value)
		{
			dl->color[0] = !!(effects & EF_RED);
			dl->color[1] = !!(effects & EF_GREEN);
			dl->color[2] = !!(effects & EF_BLUE);
		}
	}
}

/*
===============
CL_SmoothcamCubic -- woods #smoothcam

Smoother interpolation of the observer setangle stream.  The linear lerp pans
at constant angular velocity within each snapshot interval and the velocity
jumps at every boundary; at 40Hz server ticks that corner is the residual
judder eyecam viewers perceive.  This evaluates a Hermite curve over the same
interval instead: velocity-continuous during ordinary motion, with a one-sided
monotone limiter (inspired by Fritsch-Carlson) that zeroes/caps the entry
tangent at reversals and flicks so the curve can never overshoot -- at the cost
of a small velocity step in exactly those cases (unavoidable without lookahead).

Takes the same `frac` the entities interpolate with (so angles stay in step
with positions and cl_nolerp's frac=1 is honored), and requires the history
interval to be exactly [mtime[1], mtime[0]] -- a snapshot that arrived without
a setangle desyncs the two timelines, and the linear result handles that
better.  Overrides `out` and returns true only when all of that holds.
===============
*/
static qboolean CL_SmoothcamCubic (vec3_t out, float frac)
{
	int		n = cl.setangle_hist_count;
	int		j;
	double	t0, t1, t2, dt10, dt21;
	float	u, h00, h10, h01, h11;

	if (n < 3)
		return false;

	t0 = cl.setangle_hist[n-3].time;
	t1 = cl.setangle_hist[n-2].time;
	t2 = cl.setangle_hist[n-1].time;

	if (t2 != cl.mtime[0] || t1 != cl.mtime[1])
		return false;	// history doesn't span the entity interpolation interval
	dt10 = t1 - t0;
	dt21 = t2 - t1;
	if (dt10 <= 0 || dt21 <= 0 || dt10 > 0.105 || dt21 > 0.105)
		return false;	// gap or irregular cadence; linear handles it better

	u = CLAMP (0.0f, frac, 1.0f);

	h00 = ((2*u - 3)*u)*u + 1;
	h10 = ((u - 2)*u + 1)*u;
	h01 = (3 - 2*u)*u*u;
	h11 = (u - 1)*u*u;

	for (j = 0; j < 3; j++)
	{
		float a2 = cl.setangle_hist[n-1].angles[j];
		float d21 = cl.setangle_hist[n-2].angles[j] - a2;
		float d10;
		float r0, r1, s1, s2, m1;

		// unwrap the older samples relative to the newest so the curve never
		// crosses the +/-180 seam
		if (d21 > 180) d21 -= 360; else if (d21 < -180) d21 += 360;
		r1 = a2 + d21;
		d10 = cl.setangle_hist[n-3].angles[j] - cl.setangle_hist[n-2].angles[j];
		if (d10 > 180) d10 -= 360; else if (d10 < -180) d10 += 360;
		r0 = r1 + d10;

		s1 = (r1 - r0) / dt10;	// angular velocity entering the boundary
		s2 = (a2 - r1) / dt21;	// angular velocity across the newest interval

		// Entry tangent = previous interval's secant, i.e. the exit velocity of
		// the previous curve -- velocity-continuous whenever it's accepted
		// unchanged.  Monotone limits: zero it on reversals and cap it at 3x the
		// new secant so the curve stays within [r1, a2] and cannot overshoot;
		// in exactly those cases a small velocity step remains.
		if (s1 * s2 <= 0)
			m1 = 0;
		else
		{
			m1 = s1;
			if (fabsf(m1) > 3*fabsf(s2))
				m1 = (m1 > 0 ? 3 : -3) * fabsf(s2);
		}

		out[j] = h00*r1 + h10*(m1*dt21) + h01*a2 + h11*(s2*dt21);
	}
	return true;
}

static void CL_InterpolateViewAngles (float frac)
{
	int axis;

	// Lerp live server angles only when they belong to the latest snapshot.
	if (!cls.demoplayback && (cl.last_angle_time <= host_time ||
		cl.last_setangle_mtime != cl.mtime[0] || (in_attack.state & 3)))
	{
		VectorCopy (cl.viewangles, cl.lerpangles);
		return;
	}

	for (axis = 0; axis < 3; ++axis)
	{
		float delta = cl.mviewangles[0][axis] - cl.mviewangles[1][axis];
		if (delta > 180)
			delta -= 360;
		else if (delta < -180)
			delta += 360;
		cl.lerpangles[axis] = cl.mviewangles[1][axis] + frac * delta;
	}
	if (cls.demoplayback)
		return;
	if (cl_smoothcam_cubic.value > 0 && cl_smoothcam_cubic.value < 2)
		CL_SmoothcamCubic (cl.lerpangles, frac);

	// Alkaline keeps the weapon visible and sends setangle while straightening
	// the view after an instant teleport. Interpolate its roll while drawing
	// the current local aim, so interpolation doesn't pull that aim backward.
	if (!cl.eyecam && cl.observer[0] != 'y' &&
		(cl.mviewangles[0][ROLL] || cl.mviewangles[1][ROLL]) && CL_ViewWeaponModel ())
	{
		cl.lerpangles[PITCH] = cl.viewangles[PITCH];
		cl.lerpangles[YAW] = cl.viewangles[YAW];
	}
}

void CL_RefreshLiveLerpAngles (void)
{
	if (cl.smoothcam.active)
		return;	// the watched player's angles, already filtered for this frame
	if (!cls.demoplayback && (cl.last_angle_time <= host_time ||
		cl.last_setangle_mtime != cl.mtime[0] || (in_attack.state & 3)))
	{
		VectorCopy (cl.viewangles, cl.lerpangles);
	}
}

// What CL_ViewCrouch needs to know about the view player's ride. Running totals,
// so the native and CSQC crouch states each take in every change exactly once.
static double		view_platform_z;	// rendered height gained from supporting platforms
static unsigned int	view_snaps;			// times the view player was placed without moving there

/*
===============
CL_SmoothcamFilter -- woods #smoothcam

cl_smoothcam_cubic 2: lowpass the eyecam angles in real time.  Curves through the
samples can't remove what makes a remote eyecam shake: angles rounded to 1.4 degrees
(protocols 15 and 666) and cl.time stalling and jumping when packets arrive in bursts.
Two cascaded lowpasses (a critically damped spring) hide both without overshooting,
at the cost of trailing the player by about 2 * SMOOTHCAM_TAU.

Runs after the entities, so that teleports of the watched player are known.
===============
*/
#define SMOOTHCAM_TAU	0.02	// seconds per stage
#define SMOOTHCAM_JUMP	90.f	// degrees in one step: a teleport or respawn, not a turn
#define SMOOTHCAM_RELEASE	0.1	// seconds of snapshots without angles before letting go

// Called for every svc_setangle.  One frame can read several, so the total turn since the
// last frame would hide some jumps and mistake quick turns for others.
void CL_SmoothcamCheckJump (void)
{
	int i;

	for (i = 0; i < 3; i++)
		if (fabsf (AngleDifference (cl.mviewangles[0][i], cl.mviewangles[1][i])) > SMOOTHCAM_JUMP)
			cl.smoothcam.jumped = true;
}

static void CL_SmoothcamFilter (void)
{
	qboolean	was_active = cl.smoothcam.active;
	qboolean	reset = cl.smoothcam.jumped || cl.smoothcam.snaps != view_snaps;
	double		w;
	float		decay;
	int			i;

	cl.smoothcam.jumped = false;
	cl.smoothcam.snaps = view_snaps;

	// the "observer" key can arrive after the server stops steering the view, so also
	// let go once snapshots come without angles
	cl.smoothcam.active = !cls.demoplayback && cl_smoothcam_cubic.value >= 2 && !cl_nolerp.value &&
		cl.eyecam && cl.last_angle_time > host_time && !(in_attack.state & 3) &&
		cl.mtime[0] - cl.last_setangle_mtime < SMOOTHCAM_RELEASE;
	if (!cl.smoothcam.active)
		return;

	// the view entity and its angles can come in separate packets: cut to both
	if (cl.smoothcam.viewentity != cl.viewentity)
	{
		cl.smoothcam.viewentity = cl.viewentity;
		cl.smoothcam.settling = true;
		cl.smoothcam.settle_mtime = cl.last_setangle_mtime;
	}
	if (cl.smoothcam.settling)
	{
		reset = true;
		cl.smoothcam.settling = cl.last_setangle_mtime == cl.smoothcam.settle_mtime;
	}

	for (i = 0; i < 3; i++)
		if (!isfinite (cl.lerpangles[i]) || !isfinite (cl.smoothcam.pos[1][i]))	// would never decay
			reset = true;

	if (reset)
		cl.smoothcam.hold_mtime = cl.mtime[0];
	if (cl.smoothcam.hold_mtime == cl.mtime[0] || cl.last_setangle_mtime != cl.mtime[0])
		VectorCopy (cl.mviewangles[0], cl.lerpangles);	// nothing to lerp from
	if (reset || !was_active)
	{
		VectorCopy (cl.lerpangles, cl.smoothcam.pos[0]);
		VectorCopy (cl.lerpangles, cl.smoothcam.pos[1]);
	}

	// exact for a target that holds still during the frame
	w = host_frametime / SMOOTHCAM_TAU;
	decay = exp (-w);
	for (i = 0; i < 3; i++)
	{
		float *pos0 = &cl.smoothcam.pos[0][i], *pos1 = &cl.smoothcam.pos[1][i];
		float off0 = AngleDifference (*pos0, cl.lerpangles[i]);
		float off1 = off0 + AngleDifference (*pos1, *pos0);

		// kept within +/-180, or a spinning player would wear away the precision
		*pos0 = AngleDifference (cl.lerpangles[i] + off0 * decay, 0);
		*pos1 = AngleDifference (cl.lerpangles[i] + (off1 + w * off0) * decay, 0);
		cl.lerpangles[i] = *pos1;
	}
}

void CL_RelinkEntities (void)
{
	entity_t	*ent;
	int			i, active_idx;
	float		frac;
	float		bobjrotate;
	vec3_t		oldorg;
	dlight_t	*dl;
	float		frametime;
	int			modelflags;
	qboolean	hidden_viewentity;
	qboolean	jumped, classic_trail;
	const entity_t	*rider = NULL;	// view player, until the platform under it is found
	qmodel_t	*model; // woods #r2g

// determine partial update time
	frac = CL_LerpPoint ();

	frametime = cl.time - cl.oldtime;
	if (frametime < 0)
		frametime = 0;
	if (frametime > 0.1)
		frametime = 0.1;

	if (cl_numvisedicts + 64 > cl_maxvisedicts)
	{
		cl_maxvisedicts = cl_maxvisedicts+64;
		cl_visedicts = realloc(cl_visedicts, sizeof(*cl_visedicts)*cl_maxvisedicts);
	}
	cl_numvisedicts = 0;

//
// interpolate player info
//
	for (i=0 ; i<3 ; i++)
		cl.velocity[i] = cl.mvelocity[1][i] +
			frac * (cl.mvelocity[0][i] - cl.mvelocity[1][i]);

	SCR_UpdateZoom(); // woods #zoom (ironwail)

	CL_InterpolateViewAngles (frac);

	bobjrotate = anglemod(100*cl.time);

	if (!cl.active_entities_valid)
	{
		if (cl.num_entities > cl.max_active_entities)
		{
			int *grown = (int *)realloc (cl.active_entities, sizeof(*cl.active_entities) * cl.num_entities);
			if (grown)
			{
				cl.active_entities = grown;
				cl.max_active_entities = cl.num_entities;
			}
		}
		if (cl.active_entities && cl.max_active_entities >= cl.num_entities)
		{
			cl.num_active_entities = 0;
			for (i = 1, ent = cl.entities + 1; i < cl.num_entities; i++, ent++)
			{
				if (ent->model)
					cl.active_entities[cl.num_active_entities++] = i;
			}
			cl.active_entities_valid = true;
		}
	}

	// cl.onground isn't checked here: prediction only updates it once the loop gets to the player
	if (cl.viewentity > 0 && cl.viewentity < cl.num_entities &&
		cl.entities[cl.viewentity].model && cl.entities[cl.viewentity].msgtime == cl.mtime[0])
		rider = &cl.entities[cl.viewentity];

// start on the entity after the world
	for (active_idx = 0; active_idx < (cl.active_entities_valid ? cl.num_active_entities : cl.num_entities - 1); active_idx++)
	{
		i = cl.active_entities_valid ? cl.active_entities[active_idx] : (active_idx + 1);
		ent = cl.entities + i;
		if (!ent->model)
		{	// empty slot, ish.
			
 			// ericw -- efrags are only used for static entities in GLQuake
			// ent can't be static, so this is a no-op.
			//if (ent->forcelink)
			//	R_RemoveEfrags (ent);	// just became empty
			continue;
		}
		ent->eflags = ent->netstate.eflags;

// if the object wasn't included in the last packet, remove it
		if (ent->msgtime != cl.mtime[0])
		{
			ent->model = NULL;
			ent->lerpflags |= LERP_RESETMOVE|LERP_RESETANIM; //johnfitz -- next time this entity slot is reused, the lerp will need to be reset
			InvalidateTraceLineCache();
			continue;
		}

		if (ent->spawntime > cl.mtime[0] && (cls.demoplayback && cl.protocol_pext2)) // woods (iw) #democontrols
		{
			ent->model = NULL;
			ent->lerpflags |= LERP_RESETMOVE | LERP_RESETANIM;
			InvalidateTraceLineCache();

			continue;
		}

		hidden_viewentity = (i == cl.viewentity && !chase_active.value);
		VectorCopy (ent->origin, oldorg);

		CL_ClientsidePowerupColor(ent, i); // woods
		CL_DemoEyesMaybeAnimate(ent, i); // woods #demoeyes
		CL_CTFPugSwapEntityModel(ent); // woods #ctfpubmodels

		{
			qboolean predicted = false;
			// a jump this frame: a new, reappearing or rewound entity (snapped), or a teleport.
			// Not forcelink alone: movestep entities get it on every update, and CL_LerpEntity
			// then skips its teleport check, so test their update delta here. LERP_RESETMOVE
			// can't serve either: only alias drawing clears it, so it lingers.
			jumped = CL_EntitySnappedOrStepJumped (ent);
			if (CL_LerpEntity(ent, ent->origin, ent->angles, frac, &predicted))
			{
				ent->lerpflags |= LERP_RESETMOVE;
				if (!predicted)
					jumped = true;
			}
			if (i == cl.viewentity)
			{
				PMCL_SetLegacyGlobals(ent, predicted);
				if (jumped)
				{
					view_snaps++;
					view_platform_z = 0;	// keeps the total small: a snap discards it anyway
				}
			}
		}
		classic_trail = false;

		if (ent->netstate.tagentity)
		if (!CL_AttachEntity(ent, frac))
		{
			//can't draw it if we don't know where its parent is.
			continue;
		}

		modelflags = CL_EntityModelFlags (ent);

		if (hidden_viewentity && cl.stats[STAT_HEALTH] <= 0)
		{
			PScript_DelinkTrailstate(&ent->trailstate);
			PScript_DelinkTrailstate(&ent->emitstate);
			CL_ResetTrail(ent);
			ent->forcelink = ent->snapped = false;
			continue;
		}

		// scripted trails and effects run from oldorg: don't streak them across a jump,
		// and drop the trail state so a beam trail doesn't reconnect to its old endpoint
		if (jumped)
		{
			VectorCopy (ent->origin, oldorg);
			PScript_DelinkTrailstate(&ent->trailstate);
		}

		// smooth only steps relative to the rendered deck. The first platform found is
		// enough: at a seam between two, both carry the player by the same amount.
		// bobbing pickups aren't platforms, and oldorg has their bob in it.
		if (rider && ent != rider && ent->origin[2] != oldorg[2] &&
			!(modelflags & EF_ROTATE) && CL_OnPlatform (rider, ent))
		{
			view_platform_z += ent->origin[2] - oldorg[2];
			rider = NULL;
		}

// rotate binary objects locally
		if (modelflags & EF_ROTATE)
		{ 
			ent->angles[1] = bobjrotate;
			if (cl_bobbing.value) // woods (joequake #weaponbob)
				ent->origin[2] += sin(bobjrotate / 90 * M_PI) * 5 + 5;
		}

		// classic trails restart wherever the entity jumped to (after the bob offset, so the
		// next segment starts on the drawn origin). from ironwail ff8a8f4
		if (jumped)
			CL_ResetTrail(ent);

		if (ent->effects & EF_BRIGHTFIELD) // woods add ef_brightfield support
			if (PScript_RunParticleEffectTypeString(oldorg, NULL, frametime, "EF_BRIGHTFIELD") && !CL_DemoSeekActive())
				R_EntityParticles (ent); // R_EntityParticles aka Classic_BrightField

		if (ent->effects & EF_MUZZLEFLASH)
		{
			if (cl_muzzleflash.value) // woods #muzzleflash
			{ 
				vec3_t		fv, rv, uv;

				dl = CL_AllocDlight (i);
				VectorCopy (ent->origin,  dl->origin);
				dl->origin[2] += 16;
				AngleVectors (ent->angles, fv, rv, uv);

				VectorMA (dl->origin, 18, fv, dl->origin);
				dl->radius = 200 + (rand() & 31);
				dl->minlight = 32;
				dl->die = cl.time + 0.1;
			}

			//johnfitz -- assume muzzle flash accompanied by muzzle flare, which looks bad when lerped
			if (r_lerpmodels.value < 2) // woods #lerp3
			{
				if (ent == &cl.entities[cl.viewentity])
					cl.viewent.lerpflags |= LERP_RESETANIM|LERP_RESETANIM2; //no lerping for two frames
				else
					ent->lerpflags |= LERP_RESETANIM|LERP_RESETANIM2; //no lerping for two frames
			}

			if (r_lerpmodels.value == 3) // woods #lerp3 adjusted lerping for smoother non overlapped frames
			{
				if (cl.viewent.model)

					// allow lerpmodels 2 on these, but we're gonna skip frame 1
					if (strcmp(cl.viewent.model->name, "progs/v_shot2.mdl") // ssg
						&& strcmp(cl.viewent.model->name, "progs/v_nail2.mdl")  // sng
						&& strcmp(cl.viewent.model->name, "progs/v_rock2.mdl")  // rl
						&& strcmp(cl.viewent.model->name, "progs/v_light.mdl")) // lg
					{
						if (ent == &cl.entities[cl.viewentity])
							cl.viewent.lerpflags |= LERP_RESETANIM | LERP_RESETANIM2; //no lerping for two frames
						else
							ent->lerpflags |= LERP_RESETANIM | LERP_RESETANIM2; //no lerping for two frames
					}

				if (cl.viewent.frame < 1)
					cl.viewent.lerpflags |= LERP_RESETANIM;
			}
			//johnfitz
		}

		// woods deadbodyfilter default #deadbody

		if (((ent->model->type == mod_alias) && cl.gametype == GAME_DEATHMATCH) && cl_deadbodyfilter.value)
			if (ent->frame == 49 || ent->frame == 60 || ent->frame == 69 || ent->frame == 84 || ent->frame == 93 || ent->frame == 102)
				continue;

		if (cl_r2g.value && (ent->netstate.modelindex == rocketcache) && rocketcache != 1 && grenadecache != 1) // woods #r2g
		{
			if (grenadecache >= 0 && grenadecache < sizeof(cl.model_precache) / sizeof(cl.model_precache[0]) && cl.model_precache[grenadecache])
			{
				model = cl.model_precache[grenadecache];
				cl.model_precache[grenadecache]->fromrl = 1;
				ent->model = model;
				modelflags -= EF_ROCKET;
			}
		}
		else
		{
			if (grenadecache >= 0 && grenadecache < sizeof(cl.model_precache) / sizeof(cl.model_precache[0]) && cl.model_precache[grenadecache])
			{
				cl.model_precache[grenadecache]->fromrl = 0;
			}
		}

		if (ent->effects & EF_BRIGHTLIGHT)
		{
			dl = CL_AllocDlight (i);
			VectorCopy (ent->origin,  dl->origin);
			dl->origin[2] += 16;
			dl->radius = r_poweruplightflicker.value ? 400 + (rand() & 31) : 416;
			dl->die = cl.time + 0.1; //R00k was .001
		}
		if (ent->effects & EF_CANDLELIGHT)
		{
			// QEX projectile glow is steady and independent of powerup-light preferences.
			dl = CL_AllocDlight (i);
			VectorCopy (ent->origin, dl->origin);
			dl->radius = CL_QEX_CANDLELIGHT_RADIUS;
			dl->die = cl.time + 0.001;
			dl->color[0] = 1.0f;
			dl->color[1] = 0.55f;
			dl->color[2] = 0.25f;
		}
		if (ent->effects & (EF_DIMLIGHT|EF_RED|EF_BLUE|EF_GREEN))
		{
			dl = CL_AllocDlight (i);
			VectorCopy (ent->origin,  dl->origin);
			dl->radius = r_poweruplightflicker.value ? 200 + (rand() & 31) : 216;
			dl->die = cl.time + 0.1; //R00k was .001

			if (((ent->effects & (EF_RED|EF_BLUE|EF_GREEN)) && r_coloredpowerupglow.value)) // woods
			{
				dl->color[0] = !!(ent->effects&EF_RED);
				dl->color[1] = !!(ent->effects&EF_GREEN);
				dl->color[2] = !!(ent->effects&EF_BLUE);
			}
		}

#ifdef PSET_SCRIPT
		if (cl.paused)
			;
		else if (ent->netstate.traileffectnum > 0 && ent->netstate.traileffectnum < MAX_PARTICLETYPES)
		{
			vec3_t axis[3];
			AngleVectors(ent->angles, axis[0], axis[1], axis[2]);
			PScript_ParticleTrail(oldorg, ent->origin, cl.particle_precache[ent->netstate.traileffectnum].index, frametime, i, axis, &ent->trailstate);
		}
		else if (ent->model->traileffect >= 0)
		{
			vec3_t axis[3];
			AngleVectors(ent->angles, axis[0], axis[1], axis[2]);
			PScript_ParticleTrail(oldorg, ent->origin, ent->model->traileffect, frametime, i, axis, &ent->trailstate);
		}
		else
#endif
			if (modelflags & EF_GIB)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_BLOOD"))
				classic_trail = CL_RocketTrail(ent, 2); // woods(ironwail) #pemission
		}
		else if (modelflags & EF_ZOMGIB)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_SLIGHTBLOOD"))
				classic_trail = CL_RocketTrail(ent, 4); // woods(ironwail) #pemission
		}
		else if (modelflags & EF_TRACER)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_WIZSPIKE"))
				classic_trail = CL_RocketTrail(ent, 3); // woods(ironwail) #pemission
		}
		else if (modelflags & EF_TRACER2)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_KNIGHTSPIKE"))
				classic_trail = CL_RocketTrail(ent, 5); // woods(ironwail) #pemission
		}
		else if (modelflags & EF_ROCKET)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_ROCKET"))
				classic_trail = CL_RocketTrail(ent, 0); // woods(ironwail) #pemission
			if (r_rocketlight.value) // woods eliminate rocket light #rocketlight
			{
				dl = CL_AllocDlight (i);
				VectorCopy (ent->origin, dl->origin);
				dl->radius = 200 * (bound(0, r_rocketlight.value, 1));
				dl->die = cl.time + 0.01;
			}
		}
		else if (modelflags & EF_GRENADE)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_GRENADE"))
				classic_trail = CL_RocketTrail(ent, 1); // woods(ironwail) #pemission
		}
		else if (modelflags & EF_TRACER3)
		{
			if (PScript_EntParticleTrail(oldorg, ent, "TR_VORESPIKE"))
				classic_trail = CL_RocketTrail(ent, 6); // woods(ironwail) #pemission
		}

		// keep the trail start current while no classic trail runs, so an entity that walks
		// somewhere and then switches to a trail model (a gibbed head) doesn't streak from
		// where it last trailed or spawned
		if (!classic_trail)
			CL_ResetTrail(ent);

		ent->forcelink = ent->snapped = false;

#ifdef PSET_SCRIPT
		if (ent->netstate.emiteffectnum > 0)
		{
			vec3_t axis[3];
			AngleVectors(ent->angles, axis[0], axis[1], axis[2]);
			if (ent->model->type == mod_alias)
				axis[0][2] *= -1;	//stupid vanilla bug
			PScript_RunParticleEffectState(ent->origin, axis[0], frametime, cl.particle_precache[ent->netstate.emiteffectnum].index, &ent->emitstate);
		}
		else if (ent->model->emiteffect >= 0)
		{
			vec3_t axis[3];
			AngleVectors(ent->angles, axis[0], axis[1], axis[2]);
			if (ent->model->flags & MOD_EMITFORWARDS)
			{
				if (ent->model->type == mod_alias)
					axis[0][2] *= -1;	//stupid vanilla bug
			}
			else
				VectorScale(axis[2], -1, axis[0]);
			PScript_RunParticleEffectState(ent->origin, axis[0], frametime, ent->model->emiteffect, &ent->emitstate);
			if (ent->model->flags & MOD_EMITREPLACE)
				continue;
		}
#endif

		if (hidden_viewentity)
			continue;

		// woods #demoeyecam - hide chased player model when rendering demo eyecam
		if (cls.demoplayback && cl_demo_eyecam.value && cl.demo_eyecam_target > 0 && i == cl.demo_eyecam_target)
			continue;

		if (cl_numvisedicts < cl_maxvisedicts)
		{
			cl_visedicts[cl_numvisedicts] = ent;
			cl_numvisedicts++;
		}
	}

	CL_AddSinglePlayerCTFFallbackStaticLights ();
	CL_SmoothcamFilter ();

	// viewmodel. last, for transparency reasons.
	ent = &cl.viewent;

	// woods #demoeyecam - try to show weapon for demo eyecam target
	if (cls.demoplayback && cl_demo_eyecam.value && cl.demo_eyecam_target > 0)
	{
		int target = cl.demo_eyecam_target;
		int playernum = target - 1;
		qboolean have_weapon = false;
		const char *weapon_name = NULL;

		// Avoid carrying stale weapon models between target changes.
		ent->model = NULL;

		// Try to derive weapon from target player items (teaminfo feed).
		if (playernum >= 0 && playernum < cl.maxclients
			&& cl.scores[playernum].tinfo.time > cl.time - 1.0)
		{
			int items = cl.scores[playernum].tinfo.items;
			int j;

			// Pick best available weapon.
			if (items & IT_LIGHTNING)
				weapon_name = "progs/v_light.mdl";
			else if (items & IT_ROCKET_LAUNCHER)
				weapon_name = "progs/v_rock2.mdl";
			else if (items & IT_GRENADE_LAUNCHER)
				weapon_name = "progs/v_rock.mdl";
			else if (items & IT_SUPER_NAILGUN)
				weapon_name = "progs/v_nail2.mdl";
			else if (items & IT_NAILGUN)
				weapon_name = "progs/v_nail.mdl";
			else if (items & IT_SUPER_SHOTGUN)
				weapon_name = "progs/v_shot2.mdl";
			else if (items & IT_SHOTGUN)
				weapon_name = "progs/v_shot.mdl";
			else
				weapon_name = "progs/v_axe.mdl";

			// Resolve model from precache table.
			for (j = 1; j < MAX_MODELS; j++)
			{
				if (cl.model_precache[j] && !strcmp(cl.model_precache[j]->name, weapon_name))
				{
					ent->model = cl.model_precache[j];
					have_weapon = true;
					break;
				}
			}
		}

		// In eyecam, draw a weapon model when available (ignore observer health).
		if (r_drawviewmodel.value && !chase_active.value && have_weapon && scr_viewsize.value < 130)
		{
			if (cl_numvisedicts < cl_maxvisedicts)
			{
				cl_visedicts[cl_numvisedicts] = ent;
				cl_numvisedicts++;
			}
		}
	}
	else if (r_drawviewmodel.value
		&& !chase_active.value
		&& cl.stats[STAT_HEALTH] > 0
		/* && !(cl.items & IT_INVISIBILITY)*/ // woods #ringalpha
		&& ent->model
		&& scr_viewsize.value < 130) // woods
	{
		if (cl_numvisedicts < cl_maxvisedicts)
		{
			cl_visedicts[cl_numvisedicts] = ent;
			cl_numvisedicts++;
		}
	}
}

/*
===============
CL_CalcCrouch

Smooth out stair step ups / fast elevator rises before temp entities update.
===============
*/
float CL_ViewCrouch (const vec3_t origin, qboolean onground, qboolean csqc)
{
	typedef struct
	{
		vec3_t oldorigin;
		float oldz, extracrouch, crouchspeed, offset;
		double platform_z;
		unsigned int snaps;
	} crouchstate_t;
	static crouchstate_t native = {.crouchspeed = 80}, scripted = {.crouchspeed = 80};
	crouchstate_t *state = csqc ? &scripted : &native;
	float		steptime, platform_dz;
	qboolean	snapped;
	vec3_t		odiff;

	platform_dz = view_platform_z - state->platform_z;
	state->platform_z = view_platform_z;
	snapped = state->snaps != view_snaps;
	state->snaps = view_snaps;

	if (!cl.entities || cl.viewentity < 1 || cl.viewentity >= cl.num_entities)
	{
		state->offset = 0;
		return 0;
	}


	steptime = cl.time - cl.oldtime;
	if (steptime < 0)
		steptime = 0;

	VectorSubtract (origin, state->oldorigin, odiff);
	if (snapped || DotProduct (odiff, odiff) > 48 * 48)
	{
		state->oldz = origin[2];
		state->extracrouch = 0;
		state->crouchspeed = 80;
		state->offset = 0;
		VectorCopy (origin, state->oldorigin);
		return 0;
	}
	VectorCopy (origin, state->oldorigin);

	// Ride along with the platform, or a lift faster than crouchspeed looks like
	// endless stairs. Going down only matters to a step still being smoothed.
	if (onground && (platform_dz > 0 || state->offset < 0))
		state->oldz += platform_dz;

	if (!noclip_anglehack && onground && origin[2] - state->oldz > 0)
	{
		if (origin[2] - state->oldz > 20)
		{
			if (state->crouchspeed < 160)
			{
				state->extracrouch = origin[2] - state->oldz - steptime * 200 - 15;
				state->extracrouch = q_min (state->extracrouch, 5);
			}
			state->crouchspeed = 160;
		}

		state->oldz += steptime * state->crouchspeed;
		if (state->oldz > origin[2])
			state->oldz = origin[2];
		if (origin[2] - state->oldz > 12 + state->extracrouch)
			state->oldz = origin[2] - 12 - state->extracrouch;

		state->extracrouch -= steptime * 200;
		if (state->extracrouch < 0)
			state->extracrouch = 0;

		state->offset = state->oldz - origin[2];
	}
	else
	{
		state->oldz = origin[2];
		state->offset += steptime * 150;
		if (state->offset > 0)
			state->offset = 0;
		state->crouchspeed = 80;
		state->extracrouch = 0;
	}
	return state->offset;
}

static void CL_CalcCrouch (void)
{
	if (!cl.entities || cl.viewentity < 1 || cl.viewentity >= cl.num_entities)
		cl.crouch = 0;
	else
		cl.crouch = CL_ViewCrouch(cl.entities[cl.viewentity].origin, cl.onground, false);
}

#ifdef PSET_SCRIPT
int CL_GenerateRandomParticlePrecache(const char *pname)
{	//for dpp7 compat
	size_t i;
	pname = va("%s", pname);
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!cl.particle_precache[i].name)
		{
			cl.particle_precache[i].name = strcpy(Hunk_Alloc(strlen(pname)+1), pname);
			cl.particle_precache[i].index = PScript_FindParticleType(cl.particle_precache[i].name);
			return i;
		}
		if (!strcmp(cl.particle_precache[i].name, pname))
			return i;
	}
	return 0;
}
#endif

/*
=============================================
Libcurl Web/HTTP Downloads -- woods #webdl

- Implements faster, libcurl-based file downloading.
- Downloads game assets from a map repository, not directly from the server.
- Enhances download speeds and reduces server load.

Usage: Activated during map loading for external resource downloads.
Note: Ensure correct configuration of the map repository URL.

=============================================
*/

#define MAX_URLPATH 1024
#define BYTES_TO_KB(bytes) ((bytes) / 1024.0f)
#define BYTES_TO_MB(bytes) ((bytes) / (1024.0 * 1024.0))

static void CL_AsyncDownload_FormatSize(long bytes, char *out, size_t outsize);

qboolean web2check = false;
qboolean webcheck = false;
static qboolean qwmaplist_webcheck = false;
static qboolean qwmaplist_webcheck_started = false;
qboolean stop_curl_download = false;
qboolean curl_download_active = false;
qboolean downloadedctf = false;

typedef struct
{
	qboolean active;
	qboolean done;
	qboolean success;
	qboolean aborted;
	SDL_Thread *thread;
	SDL_AtomicInt abort_requested;
	int url_count;
	int current_url;
	char filename[MAX_OSPATH];
	char tmp_path[MAX_OSPATH];
	char full_urls[2][MAX_URLPATH];
	char source_urls[2][MAX_URLPATH];
	char display_name[64];
	char error[128];
	double received;
	double total;
	long file_size;
	long response_code;
	CURLcode curl_result;
	web_download_result_t result;
	qboolean is_auto; // started by CL_CheckDownload during signon (falls back to in-protocol download on failure)
	qboolean is_optional; // optional companion of a manually downloaded map
	qboolean is_skybox; // one face attempt owned by the main-thread skybox coordinator
} async_download_t;

static async_download_t async_download;
static SDL_Mutex *async_download_mutex = NULL;
static double async_download_last_progress_print = 0.0;
static char async_download_auto_failed[MAX_OSPATH]; // last signon file whose web mirrors failed; CL_CheckDownload skips the mirrors for it and uses the in-protocol path instead

typedef struct
{
	qboolean active;
	int next_file;
	int url_count;
	char filenames[2][MAX_OSPATH];
	char urls[2][MAX_URLPATH];
} manual_map_companions_t;

static manual_map_companions_t manual_map_companions;

typedef struct {
	char* url;
	int web;
} ThreadData;

SDL_Thread* currentWebCheckThread = NULL;
SDL_Thread* currentWeb2CheckThread = NULL;
SDL_Thread* currentQWMapListCheckThread = NULL;

#define QW_MAPLIST_SOURCE_HOST "maps.quakeworld.nu"
#define QW_MAPLIST_SOURCE_URL "https://maps.quakeworld.nu/all/"


qboolean IsGithubRepoPath(const char* s)
{
	if (!s)
		return false;

	if (strstr(s, "://"))
		return false;

	const char* first = strchr(s, '/');
	if (!first)
		return false;

	// Now accepts both user/repo and user/repo/branch patterns
	return true; // Must have at least 1 slash (user/repo)
}

/*
==============================================================================
* NormalizeGithubRepoPath
*     Ensures GitHub repo paths have "/main" appended if they only have user/repo
*     e.g., "q1tools/q1tools.github.io" becomes "q1tools/q1tools.github.io/main"
*     Returns false if the normalized value would be truncated.
==============================================================================
*/
static qboolean NormalizeGithubRepoPath(const char* input, char* output, size_t output_size)
{
	if (!input || !output || output_size == 0)
        return false;

	// Count slashes to determine if we need to append "/main"
	int slash_count = 0;
	for (const char* p = input; *p; ++p)
	{
		if (*p == '/')
			slash_count++;
	}

	// If we have exactly 1 slash (user/repo), append "/main"
	if (slash_count == 1)
	{
        return (size_t)q_snprintf(output, output_size, "%s/main", input) < output_size;
	}
	else
	{
		// Otherwise, use as-is
        return q_strlcpy(output, input, output_size) < output_size;
	}
}

static const char *CL_DownloadUrlPathSeparator(const char *base)
{
    size_t len = strlen(base);
    return (len > 0 && base[len - 1] == '/') ? "" : "/";
}

static inline const char* DL_DisplayTag(const char* base, char* buf, size_t bufsz)
{
	if (IsGithubRepoPath(base))
	{
		const char* s1 = strchr(base, '/');        /* after user/ */
		const char* s2 = strchr(s1 + 1, '/');      /* after repo/ */
		size_t len = s2 ? (size_t)(s2 - s1 - 1) : strlen(s1 + 1);
		if (len >= bufsz) len = bufsz - 1;
		memcpy(buf, s1 + 1, len);
		buf[len] = '\0';
		return buf;                                /* e.g. "q1tools.github.io" */
	}
	return base;                                   /* e.g. "maps.quakeworld.nu" */
}

static qboolean CL_DownloadUrlUsesQWMapListHost(const char *url)
{
	const char *host;
	const char *end;
	size_t host_len;

	if (!url || !*url)
		return false;

	host = url;
	if (!q_strncasecmp(host, "https://", 8))
		host += 8;
	else if (!q_strncasecmp(host, "http://", 7))
		host += 7;

	if (!*host || *host == '/')
		return false;

	end = host;
	while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#')
		++end;

	host_len = end - host;
	return host_len == strlen(QW_MAPLIST_SOURCE_HOST) &&
		!q_strncasecmp(host, QW_MAPLIST_SOURCE_HOST, host_len);
}

static const char *WebCheckLabel(int web)
{
	switch (web)
	{
	case 1:
		return "cl_web_download_url";
	case 2:
		return "cl_web_download_url2";
	case 3:
		return "qwmaplist source";
	default:
		return "web download URL";
	}
}

static void WebCheckSetResult(int web, qboolean active)
{
	switch (web)
	{
	case 1:
		webcheck = active;
		break;
	case 2:
		web2check = active;
		break;
	case 3:
		qwmaplist_webcheck = active;
		break;
	}
}

/*
==============================================================================
*  GithubExtractUserRepo
*     Splits "user/repo[/branch[/dir]]" into USER and REPO.
*     Returns false if the input does not match that pattern.
==============================================================================
*/
static qboolean GithubExtractUserRepo(const char *in,
                                      char *user, size_t usz,
                                      char *repo, size_t rsz)
{
    if (!IsGithubRepoPath(in))
        return false;

    /* 1st slash separates USER / REPO */
    const char *slash1 = strchr(in, '/');
    size_t ulen = slash1 - in;                 /* bytes before first '/' */

    /* REPO ends at next slash (branch) or end of string */
    const char *slash2 = strchr(slash1 + 1, '/');
    size_t rlen = slash2 ? (size_t)(slash2 - slash1 - 1)
                         : strlen(slash1 + 1);

    /* sanity-check lengths and buffers */
    if (ulen == 0 || rlen == 0 || ulen >= usz || rlen >= rsz)
        return false;

    memcpy(user, in, ulen);          user[ulen]  = '\0';
    memcpy(repo, slash1 + 1, rlen);  repo[rlen]  = '\0';
    return true;
}

static qboolean CL_DownloadUrlUsesQ1ToolsRepo(const char *url)
{
	char normalized[MAX_URLPATH];
	char user[64], repo[64];
	const char *host, *path, *end;
	size_t host_len;

	if (!url || !*url)
		return false;

	if (IsGithubRepoPath(url))
	{
		return NormalizeGithubRepoPath(url, normalized, sizeof(normalized)) &&
			GithubExtractUserRepo(normalized, user, sizeof(user), repo, sizeof(repo)) &&
			!q_strcasecmp(user, "q1tools") &&
			!q_strcasecmp(repo, "q1tools.github.io");
	}

	host = url;
	if (!q_strncasecmp(host, "https://", 8))
		host += 8;
	else if (!q_strncasecmp(host, "http://", 7))
		host += 7;

	end = host;
	while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#')
		++end;
	host_len = end - host;

	if (host_len == strlen("q1tools.github.io") &&
		!q_strncasecmp(host, "q1tools.github.io", host_len))
		return true;

	if (host_len != strlen("github.com") ||
		q_strncasecmp(host, "github.com", host_len))
		return false;

	path = end;
	if (*path == ':')
	{
		while (*path && *path != '/' && *path != '?' && *path != '#')
			++path;
	}

	{
		const char q1tools_path[] = "/q1tools/q1tools.github.io";
		size_t q1tools_path_len = sizeof(q1tools_path) - 1;

		return !q_strncasecmp(path, q1tools_path, q1tools_path_len) &&
			(path[q1tools_path_len] == '\0' ||
			 path[q1tools_path_len] == '/' ||
			 path[q1tools_path_len] == '?' ||
			 path[q1tools_path_len] == '#');
	}
}

static qboolean CL_ModDownloadRepoPathOkay(const char *url)
{
	const char *segment;
	const char *p;
	int slash_count = 0;

	if (!IsGithubRepoPath(url))
		return false;

	segment = url;
	for (p = url; ; p++)
	{
		if (*p == '/' || *p == '\0')
		{
			size_t len = (size_t)(p - segment);

			if (len == 0 ||
				(len == 1 && segment[0] == '.') ||
				(len == 2 && segment[0] == '.' && segment[1] == '.'))
				return false;
			if (*p == '\0')
				break;
			if (++slash_count > 2)
				return false;
			segment = p + 1;
			continue;
		}

		if (!isalnum((unsigned char)*p) &&
			*p != '.' && *p != '-' && *p != '_')
			return false;
	}

	return slash_count == 1 || slash_count == 2;
}

/* Resolve a cl_web_download_url[2] value to a "user/repo[/branch]" download repo.
 * Any GitHub repo path is accepted, not just q1tools, so a third party can host
 * their own moddownloads.json + release assets and point the cvar at it. Full
 * URL forms (https://...) are not converted; use the bare "user/repo" path. */
static qboolean CL_ModDownloadRepoFromUrl(const char *url, char *out, size_t outsize)
{
	if (!out || outsize == 0)
		return false;

	if (!CL_ModDownloadRepoPathOkay(url))
		return false;

	return q_strlcpy(out, url, outsize) < outsize;
}

static qboolean CL_ModDownloadRepoSelect(char *out, size_t outsize,
	qboolean require_available)
{
	char url1_repo[MAX_URLPATH];
	char url2_repo[MAX_URLPATH];
	qboolean url1_valid_repo;
	qboolean url2_valid_repo;

	if (out && outsize == 0)
		return false;

	url1_valid_repo = CL_ModDownloadRepoFromUrl(cl_web_download_url.string,
		url1_repo, sizeof(url1_repo));
	url2_valid_repo = CL_ModDownloadRepoFromUrl(cl_web_download_url2.string,
		url2_repo, sizeof(url2_repo));

	if (url1_valid_repo && webcheck)
		return !out || q_strlcpy(out, url1_repo, outsize) < outsize;
	if (url2_valid_repo && web2check)
		return !out || q_strlcpy(out, url2_repo, outsize) < outsize;
	if (require_available)
	{
		if (out)
			out[0] = '\0';
		return false;
	}
	if (url1_valid_repo)
		return !out || q_strlcpy(out, url1_repo, outsize) < outsize;
	if (url2_valid_repo)
		return !out || q_strlcpy(out, url2_repo, outsize) < outsize;

	if (out)
		out[0] = '\0';
	return false;
}

qboolean CL_ModDownloadRepo(char *out, size_t outsize)
{
	if (!out || outsize == 0)
		return false;

	return CL_ModDownloadRepoSelect(out, outsize, false);
}

/* True when the active download repo is the canonical q1tools site. The bundled
 * bootstrap mod list is q1tools-specific, so it is only seeded for that repo;
 * any other configured repo starts empty and waits for its own manifest. */
qboolean CL_DownloadRepoIsQ1Tools(void)
{
	char repo[MAX_URLPATH];

	if (!CL_ModDownloadRepo(repo, sizeof(repo)))
		return false;

	return CL_DownloadUrlUsesQ1ToolsRepo(repo);
}

/*
==============================================================================
* CL_GithubReleasesUrls
*     Builds the GitHub Releases API URL and the asset-download URL prefix for a
*     "user/repo[/branch...]" path such as cl_web_download_url. Either output may
*     be NULL. Returns false if the value is not a GitHub repo path or an output
*     buffer is too small.
==============================================================================
*/
qboolean CL_GithubReleasesUrls(const char *repopath,
	char *api_url, size_t api_sz,
	char *asset_prefix, size_t prefix_sz)
{
	char user[64], repo[64];

	if (!GithubExtractUserRepo(repopath, user, sizeof(user), repo, sizeof(repo)))
		return false;

	if (api_url && api_sz &&
		(size_t)q_snprintf(api_url, api_sz,
			"https://api.github.com/repos/%s/%s/releases?per_page=100",
			user, repo) >= api_sz)
		return false;

	if (asset_prefix && prefix_sz &&
		(size_t)q_snprintf(asset_prefix, prefix_sz,
			"https://github.com/%s/%s/releases/download/",
			user, repo) >= prefix_sz)
		return false;

	return true;
}

/*
==============================================================================
* CL_GithubRawPrefix
*     Builds the raw.githubusercontent.com URL prefix for a "user/repo" path,
*     e.g. "https://raw.githubusercontent.com/USER/REPO/", for validating that a
*     tree-asset download URL belongs to the configured repo. Returns false on
*     error.
==============================================================================
*/
qboolean CL_GithubRawPrefix(const char *repopath, char *out, size_t outsize)
{
	char user[64], repo[64];

	if (!GithubExtractUserRepo(repopath, user, sizeof(user), repo, sizeof(repo)))
		return false;

	return (size_t)q_snprintf(out, outsize,
		"https://raw.githubusercontent.com/%s/%s/", user, repo) < outsize;
}

/*
==============================================================================
* CL_GithubRawFileUrl
*     Builds the raw.githubusercontent.com URL for a file in a
*     "user/repo[/branch]" path, e.g.
*     "https://raw.githubusercontent.com/USER/REPO/REF/SUBPATH". Uses the
*     explicit branch from the path when present, otherwise "HEAD" (which raw
*     resolves to the repo's default branch). Returns false on a non-repo path
*     or overflow.
==============================================================================
*/
qboolean CL_GithubRawFileUrl(const char *repopath, const char *subpath,
	char *out, size_t outsize)
{
	char user[64], repo[64], branch[128];
	const char *s1, *s2, *ref = "HEAD";
	size_t blen;

	if (!subpath || !*subpath)
		return false;
	if (!GithubExtractUserRepo(repopath, user, sizeof(user), repo, sizeof(repo)))
		return false;

	/* An explicit branch is the third path segment (after the second '/'). */
	s1 = strchr(repopath, '/');
	s2 = s1 ? strchr(s1 + 1, '/') : NULL;
	if (s2 && s2[1])
	{
		blen = strcspn(s2 + 1, "/");
		if (blen > 0 && blen < sizeof(branch))
		{
			memcpy(branch, s2 + 1, blen);
			branch[blen] = '\0';
			ref = branch;
		}
	}

	return (size_t)q_snprintf(out, outsize,
		"https://raw.githubusercontent.com/%s/%s/%s/%s",
		user, repo, ref, subpath) < outsize;
}

qboolean CL_ModDownloadsAvailable(void)
{
	if (cls.state == ca_dedicated)
		return false;

	return CL_ModDownloadRepoSelect(NULL, 0, true);
}

static qboolean CL_WebDownloadShouldCheckAtStartup(const char *url,
	const char *default_string)
{
	/* Auto-ping the default source and any GitHub repo path at boot so the mod
	 * downloads menu can resolve its reachability without the user re-setting
	 * the cvar. */
	return url && *url &&
		(!strcmp(url, default_string) ||
		 IsGithubRepoPath(url));
}


static SDL_AtomicInt webcheck_abort; // set at shutdown so quit doesn't block on in-flight HEAD requests (up to CURLOPT_TIMEOUT)

static int WebCheck_AbortCallback (void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	(void)clientp; (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
	return SDL_GetAtomicInt(&webcheck_abort) ? 1 : 0;
}

int checkWebsite (void* ptr)  // ping the potential websites in advance
{
	ThreadData* data = (ThreadData*)ptr;

	if (data == NULL || data->url == NULL)
	{
		free(data);
		return -1;
	}

	for (const char* p = data->url; *p; ++p)
		if ((unsigned char)*p <= 32 || ((unsigned char)*p & 0x80))
		{
			WebCheckSetResult(data->web, false);
			free(data->url);
			free(data);
			return 0;
		}

	/* user/repo[/branch] names may only use A-Z a-z 0-9 . _ - and / */
	if (IsGithubRepoPath(data->url))
	{
		for (const char* p = data->url; *p; ++p)
			if (!isalnum((unsigned char)*p) &&
				*p != '/' && *p != '.' && *p != '-' && *p != '_')
			{
				WebCheckSetResult(data->web, false);
				free(data->url);
				free(data);
				return 0;
			}
	}

	CURL* curl = curl_easy_init();
	if (curl == NULL) {
		WebCheckSetResult(data->web, false);
		free(data->url);
		free(data);
		return -1;
	}

	char fullurl[MAX_URLPATH];
	char user[64], repo[64];

	// Normalize the URL to include /main if needed for GitHub repo paths
	char normalized_url[MAX_URLPATH];
	if (IsGithubRepoPath(data->url))
	{
		if (!NormalizeGithubRepoPath(data->url, normalized_url, sizeof(normalized_url)) ||
			!GithubExtractUserRepo(normalized_url, user, sizeof(user), repo, sizeof(repo)) ||
			(size_t)q_snprintf(fullurl, sizeof(fullurl), "https://github.com/%s/%s", user, repo) >= sizeof(fullurl))
			goto invalid_url;
	}
	else if (!strstr(data->url, "://"))
	{
		if ((size_t)q_snprintf(fullurl, sizeof(fullurl), "https://%s/", data->url) >= sizeof(fullurl))
			goto invalid_url;
	}
	else
	{
		if (q_strlcpy(fullurl, data->url, sizeof(fullurl)) >= sizeof(fullurl))
			goto invalid_url;
	}

	curl_easy_setopt(curl, CURLOPT_URL, fullurl);
	curl_easy_setopt(curl, CURLOPT_NOBODY, 1L); // HEAD request
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, WebCheck_AbortCallback);

	CURLcode res = NET_CurlEasyPerform(curl);
	if (res == CURLE_OK)
	{
		WebCheckSetResult(data->web, true);
	}
	else
	{
		Con_DPrintf("%s %s is not responsive: %s\n",
			WebCheckLabel(data->web), data->url, curl_easy_strerror(res));
		WebCheckSetResult(data->web, false);
	}

	curl_easy_cleanup(curl);

	free(data->url);
	free(data);

    return 0;

invalid_url:
    Con_DPrintf("%s %s is invalid or too long\n", WebCheckLabel(data->web), data->url);
    WebCheckSetResult(data->web, false);

    curl_easy_cleanup(curl);
    free(data->url);
    free(data);

	return 0;
}

SDL_Thread* webDownloadCheck (const char* url, int webId)
{
	SDL_Thread* thread;
	ThreadData* data = (ThreadData*)malloc(sizeof(ThreadData));

	if (data == NULL)
	{
		Con_DPrintf("Error: Memory allocation failure in webDownloadCheck\n");
		return NULL;
	}

	data->url = strdup(url);
	if (data->url == NULL)
	{
		Con_DPrintf("Error: URL duplication failure in webDownloadCheck\n");
		free(data);
		return NULL;
	}

	data->web = webId;

	// Re-arm the abort flag: it is only ever raised at shutdown, so a fresh probe
	// must clear it in case a future (non-terminal) teardown ever leaves it set.
	SDL_SetAtomicInt(&webcheck_abort, 0);

	thread = SDL_CreateThread(checkWebsite, "CheckWebsiteThread", (void*)data);
	if (thread == NULL) 
	{
		Con_DPrintf("Error: SDL_CreateThread failed in webDownloadCheck\n");
		free(data->url);
		free(data);
		return NULL;
	}

	Con_DPrintf("CheckWebsiteThread created in webDownloadCheck\n");

	return thread;
}

static qboolean QWMapListSourceIsConfiguredWebDownload(void)
{
	return CL_DownloadUrlUsesQWMapListHost(cl_web_download_url.string) ||
		CL_DownloadUrlUsesQWMapListHost(cl_web_download_url2.string);
}

static qboolean CL_AnyWebDownloadServerActive(void)
{
	return (webcheck && cl_web_download_url.string != NULL && cl_web_download_url.string[0] != '\0') ||
		(web2check && cl_web_download_url2.string != NULL && cl_web_download_url2.string[0] != '\0');
}

static void QWMapListWebCheckStart(void)
{
	SDL_Thread *thread;

	if (cls.state == ca_dedicated)
		return;

	if (QWMapListSourceIsConfiguredWebDownload())
		return;

	if (qwmaplist_webcheck_started)
		return;

	qwmaplist_webcheck = false;
	qwmaplist_webcheck_started = true;
	thread = webDownloadCheck(QW_MAPLIST_SOURCE_URL, 3);
	if (thread != NULL)
		currentQWMapListCheckThread = thread;
	else
		qwmaplist_webcheck_started = false;
}

static void QWMapListWebCheckReset(void)
{
	if (currentQWMapListCheckThread != NULL)
	{
		SDL_WaitThread(currentQWMapListCheckThread, NULL);
		currentQWMapListCheckThread = NULL;
	}

	qwmaplist_webcheck = false;
	qwmaplist_webcheck_started = false;
}

void CL_WebDownloadChecks_Abort(void)
{
	SDL_SetAtomicInt(&webcheck_abort, 1);
}

static void CL_WebDownloadChecks_Shutdown(void)
{
	CL_WebDownloadChecks_Abort(); // in case a quit path skipped Host_Quit_f

	if (currentWebCheckThread != NULL)
	{
		SDL_WaitThread(currentWebCheckThread, NULL);
		currentWebCheckThread = NULL;
	}

	if (currentWeb2CheckThread != NULL)
	{
		SDL_WaitThread(currentWeb2CheckThread, NULL);
		currentWeb2CheckThread = NULL;
	}

	if (currentQWMapListCheckThread != NULL)
	{
		SDL_WaitThread(currentQWMapListCheckThread, NULL);
		currentQWMapListCheckThread = NULL;
	}
}

void CL_QWMapListDownloadsRetry(void)
{
	if (cls.state == ca_dedicated)
		return;

	if (currentWebCheckThread != NULL)
	{
		SDL_WaitThread(currentWebCheckThread, NULL);
		currentWebCheckThread = NULL;
	}

	webcheck = false;
	if (cl_web_download_url.string != NULL && cl_web_download_url.string[0] != '\0')
		currentWebCheckThread = webDownloadCheck(cl_web_download_url.string, 1);

	if (currentWeb2CheckThread != NULL)
	{
		SDL_WaitThread(currentWeb2CheckThread, NULL);
		currentWeb2CheckThread = NULL;
	}

	web2check = false;
	if (cl_web_download_url2.string != NULL && cl_web_download_url2.string[0] != '\0')
		currentWeb2CheckThread = webDownloadCheck(cl_web_download_url2.string, 2);

	QWMapListWebCheckReset();
	QWMapListWebCheckStart();
}

qboolean CL_QWMapListDownloadsAvailable(void)
{
	qboolean url1_maps = CL_DownloadUrlUsesQWMapListHost(cl_web_download_url.string);
	qboolean url2_maps = CL_DownloadUrlUsesQWMapListHost(cl_web_download_url2.string);
	qboolean source_available;

	if (cls.state == ca_dedicated)
		return false;

	if (url1_maps || url2_maps)
		source_available = (url1_maps && webcheck) || (url2_maps && web2check);
	else
	{
		QWMapListWebCheckStart();
		source_available = qwmaplist_webcheck;
	}

	return source_available && CL_AnyWebDownloadServerActive();
}

void WebCheckCallback_f (cvar_t* var)
{
	if (currentWebCheckThread != NULL)
	{
		SDL_WaitThread(currentWebCheckThread, NULL); // Wait for the current thread to finish
		currentWebCheckThread = NULL; // Reset the pointer
	}

	webcheck = false;
	QWMapListWebCheckReset();

	if (cl_web_download_url.string != NULL && cl_web_download_url.string[0] != '\0')
	{
		currentWebCheckThread = webDownloadCheck(cl_web_download_url.string, 1);
	}

	QWMapListWebCheckStart();
}

void Web2CheckCallback_f (cvar_t* var)
{
	if (currentWeb2CheckThread != NULL) 	// Wait for the current thread to finish, if it exists
	{
		SDL_WaitThread(currentWeb2CheckThread, NULL); // Wait for the current thread to complete
		currentWeb2CheckThread = NULL; // Reset the pointer
	}

	web2check = false;
	QWMapListWebCheckReset();

	if (cl_web_download_url2.string != NULL && cl_web_download_url2.string[0] != '\0')
	{
		currentWeb2CheckThread = webDownloadCheck(cl_web_download_url2.string, 2);
	}

	QWMapListWebCheckStart();
}

void WebCheckInit (void) // runs at launch in CL_Init if default values
{
	char* webearly = NULL;
	char* web2early = NULL;
	qboolean checked_web = false;
	qboolean checked_web2 = false;

	if (CFG_OpenConfig("config.cfg") == 0) // get these early config values
	{
		webearly = CFG_ReadCvarValue("cl_web_download_url");
		web2early = CFG_ReadCvarValue("cl_web_download_url2");
		CFG_CloseConfig();
	}

	if (webearly != NULL && webearly[0] != '\0')
		if (!strcmp(webearly, cl_web_download_url.default_string))
		{
			WebCheckCallback_f(&cl_web_download_url);
			checked_web = true;
		}
	if (web2early != NULL && web2early[0] != '\0')
		if (!strcmp(web2early, cl_web_download_url2.default_string))
		{
			Web2CheckCallback_f(&cl_web_download_url2);
			checked_web2 = true;
		}

	if (!checked_web && webearly == NULL &&
		cl_web_download_url.string != NULL && cl_web_download_url.string[0] != '\0' &&
		CL_WebDownloadShouldCheckAtStartup(cl_web_download_url.string,
			cl_web_download_url.default_string))
	{
		WebCheckCallback_f(&cl_web_download_url);
		checked_web = true;
	}

	if (!checked_web2 && web2early == NULL &&
		cl_web_download_url2.string != NULL && cl_web_download_url2.string[0] != '\0' &&
		CL_WebDownloadShouldCheckAtStartup(cl_web_download_url2.string,
			cl_web_download_url2.default_string))
	{
		Web2CheckCallback_f(&cl_web_download_url2);
		checked_web2 = true;
	}

	if (webearly != NULL)
	{
		free(webearly);
		webearly = NULL;
	}

	if (web2early != NULL)
	{
		free(web2early);
		web2early = NULL;
	}

	QWMapListWebCheckStart();
}

void CL_InitWebDownloads(qboolean run_checks)
{
    if (!(cl_web_download_url.flags & CVAR_REGISTERED))
        Cvar_RegisterVariable (&cl_web_download_url); // woods #webdl
    if (!(cl_web_download_url2.flags & CVAR_REGISTERED))
        Cvar_RegisterVariable (&cl_web_download_url2); // woods #webdl

    if (!run_checks)
        return;

    Cvar_SetCallback (&cl_web_download_url, &WebCheckCallback_f); // woods #webdl
    Cvar_SetCallback (&cl_web_download_url2, &Web2CheckCallback_f); // woods #webdl

    WebCheckInit (); // woods -- check if the web download servers are live at launch (threaded) #webdl
}

static void CL_DownloadProgress_Begin(const char *filename)
{
	DL_FreeBlocks();
	cls.download.chunksequence_valid = false;
	cls.download.active = true;
	cls.download.chunked = false;
	cls.download.completedbytes = 0;
	cls.download.ratebytes = 0;
	cls.download.rate = 0;
	cls.download.ratetime = realtime;
	cls.download.chunkedstaleuntil = 0;
	cls.download.percent = -1.0f;
	cls.download.received = 0.0;
	cls.download.total = 0.0;
	cls.download.starttime = (float)realtime;
	cls.download.savename[0] = '\0';
	if (filename)
		q_strlcpy(cls.download.current, filename, sizeof(cls.download.current));
}

static qboolean CL_DownloadProgress_Update(double received, double total)
{
	double credited, dt, bytes_per_second;
	qboolean completed;

	if (received < 0.0)
		received = 0.0;
	if (total < 0.0)
		total = 0.0;

	credited = received - cls.download.received;
	if (credited > 0.0)
	{
		if (credited >= (double)(UINT_MAX - cls.download.ratebytes))
			cls.download.ratebytes = UINT_MAX;
		else
			cls.download.ratebytes += (unsigned int)credited;
	}

	cls.download.received = received > 0.0 ? received : 0.0;
	cls.download.total = total > 0.0 ? total : 0.0;

	if (cls.download.total > 0.0)
	{
		double percent = (cls.download.received * 100.0) / cls.download.total;
		if (percent < 0.0)
			percent = 0.0;
		else if (percent > 100.0)
			percent = 100.0;
		cls.download.percent = (float)percent;
	}
	else
		cls.download.percent = -1.0f;

	completed = total > 0.0 && received >= total;
	if (credited <= 0.0 ||
		(realtime < cls.download.ratetime + 1.0 && !completed))
		return false;

	dt = realtime - cls.download.ratetime;
	if (dt <= 0.0)
		dt = 1.0;
	bytes_per_second = cls.download.ratebytes / dt;
	cls.download.rate = bytes_per_second >= INT_MAX ? INT_MAX :
		(int)bytes_per_second;
	cls.download.ratebytes = 0;
	cls.download.ratetime = realtime;
	return true;
}

/* csprogs.dat is the one .dat a server may send: it is requested by its
 * fixed name and saved under its hash (csprogsvers/<hash>.dat), so servers
 * running different builds never overwrite each other's copy. */
#define CL_CSPROGS_DOWNLOAD_NAME "csprogs.dat"
#define CL_CSPROGS_MAX_SIZE (50*1024*1024)	// same cap the server applies to any download
static unsigned int cl_csprogs_expected_hash;
static unsigned int cl_csprogs_expected_size;

static qboolean CL_DownloadIsCSProgs(const char *relative_path)
{
	return relative_path && cls.download.savename[0] &&
		!strcmp(relative_path, CL_CSPROGS_DOWNLOAD_NAME) &&
		!strcmp(relative_path, cls.download.current);
}

/* A transfer start's size for csprogs.dat must match *csprogssize and the cap,
 * checked before any temp file is opened. Other downloads always pass. */
static qboolean CL_DownloadSizeOkay(unsigned int size)
{
	if (!CL_DownloadIsCSProgs(cls.download.current))
		return true;
	if (size > CL_CSPROGS_MAX_SIZE || (cl_csprogs_expected_size && size != cl_csprogs_expected_size))
	{
		Con_Warning("Server offered %s with the wrong size (%u bytes)\n", CL_CSPROGS_DOWNLOAD_NAME, size);
		return false;
	}
	return true;
}

static qboolean CL_DownloadNameIsValid(const char *relative_path)
{
	return COM_DownloadNameOkay(relative_path) || COM_DownloadPackageNameOkay(relative_path) ||
		CL_DownloadIsCSProgs(relative_path);
}

static qboolean CL_DownloadNameIsLoc(const char *relative_path)
{
	return relative_path &&
		!q_strncasecmp(relative_path, "locs/", 5) &&
		!q_strcasecmp(COM_FileGetExtension(relative_path), "loc");
}

#define OPTIONAL_DOWNLOAD_CACHE_FILENAME				"optional_download_cache.json"
#define OPTIONAL_DOWNLOAD_CACHE_SCHEMA_VERSION		1
#define OPTIONAL_DOWNLOAD_CACHE_MAX_FILE_SIZE		(1024 * 1024)
#define OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE			2048
#define OPTIONAL_DOWNLOAD_CACHE_MISS_RETRY_SECONDS	(30 * 24 * 60 * 60)
#define OPTIONAL_DOWNLOAD_CACHE_TRANSIENT_SECONDS	(30 * 60)

typedef struct optional_download_pending_s
{
	char filename[MAX_QPATH];
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];
	web_download_result_t web_result;
	qboolean mirror_unchecked; // a configured mirror was never asked (offline, or its probe had not finished)
} optional_download_pending_t;

static com_negative_cache_t optional_download_cache;
static optional_download_pending_t optional_download_pending;

static qboolean CL_OptionalDownloadCache_Validate(const char *filename, const char *source, void *ctx)
{
	(void)ctx;
	return CL_DownloadNameIsLoc(filename) && source && source[0];
}

static const com_negative_cache_config_t optional_download_cache_config =
{
	OPTIONAL_DOWNLOAD_CACHE_FILENAME,
	OPTIONAL_DOWNLOAD_CACHE_SCHEMA_VERSION,
	OPTIONAL_DOWNLOAD_CACHE_MAX_FILE_SIZE,
	"filename",
	"source",
	MAX_QPATH,
	OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE,
	NULL,
	NULL,
	CL_OptionalDownloadCache_Validate,
	NULL
};

static qboolean CL_WebDownloadResultIsPersistentMiss(web_download_result_t result)
{
	return result == WEB_DOWNLOAD_RESULT_NOT_FOUND ||
		result == WEB_DOWNLOAD_RESULT_INVALID;
}

static qboolean CL_ServerDownloadAvailable(void)
{
	if (allow_download.value >= 2) // woods #ftehack (3 also ignores gamedir mismatch above)
	{
		if (!cl.protocol_dpdownload && !(cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS) && cl.protocol != 666)
			return false;
		if (netquakeio)
			return false;
	}
	else
	{
		if (!cl.protocol_dpdownload && !(cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS))
			return false;
	}

	return true;
}

static qboolean CL_OptionalDownloadCache_SourceKey(char *source, size_t source_size)
{
	const char *web1 = "";
	const char *web2 = "";
	const char *server = "none";
	qboolean has_web = false;
	qboolean has_server = CL_ServerDownloadAvailable();
	int result;

	if (!source || source_size == 0)
		return false;

	/* Key the cache by configured sources, not their asynchronous probe state.
	 * Otherwise the same server and mirrors produce different entries depending
	 * on whether the web checks finished before signon. */
	if (cl_web_download_url.string && cl_web_download_url.string[0])
	{
		web1 = cl_web_download_url.string;
		has_web = true;
	}
	if (cl_web_download_url2.string && cl_web_download_url2.string[0])
	{
		web2 = cl_web_download_url2.string;
		has_web = true;
	}

	if (has_server)
	{
		const char *trueaddress = cls.netcon ? NET_QSocketGetTrueAddressString(cls.netcon) : NULL;
		if (trueaddress && trueaddress[0])
			server = trueaddress;
		else if (lastmphost[0])
			server = lastmphost;
		else
			server = "unknown";
	}

	if (!has_web && !has_server)
	{
		source[0] = '\0';
		return false;
	}

	result = q_snprintf(source, source_size, "web1=%s;web2=%s;server=%s", web1, web2, server);
	if (result < 0 || (size_t)result >= source_size)
	{
		source[0] = '\0';
		return false;
	}

	return true;
}

static qboolean CL_OptionalDownloadCache_PendingMatches(const char *filename, const char *source)
{
	return optional_download_pending.filename[0] &&
		!strcmp(optional_download_pending.filename, filename) &&
		!strcmp(optional_download_pending.source, source);
}

static void CL_OptionalDownloadCache_ClearPending(void)
{
	memset(&optional_download_pending, 0, sizeof(optional_download_pending));
}

static void CL_OptionalDownloadCache_ClearPendingIfMatch(const char *filename, const char *source)
{
	if (CL_OptionalDownloadCache_PendingMatches(filename, source))
		CL_OptionalDownloadCache_ClearPending();
}

static void CL_OptionalDownloadCache_Update(const char *filename, const char *source,
	com_negative_cache_result_t result, time_t now)
{
	if (!COM_NegativeCache_Update(&optional_download_cache,
		&optional_download_cache_config,
		filename, source, result, now,
		OPTIONAL_DOWNLOAD_CACHE_MISS_RETRY_SECONDS,
		OPTIONAL_DOWNLOAD_CACHE_TRANSIENT_SECONDS))
	{
		return;
	}

	COM_NegativeCache_SaveIfDirty(&optional_download_cache,
		&optional_download_cache_config);
}

static qboolean CL_OptionalDownloadCache_ShouldSkip(const char *filename)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];
	time_t now = time(NULL);
	time_t next_retry;

	if (!CL_DownloadNameIsLoc(filename) || now == (time_t)-1)
		return false;
	if (!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)))
		return false;

	if (!COM_NegativeCache_ShouldSkip(&optional_download_cache,
		&optional_download_cache_config, filename, source, now, &next_retry))
	{
		return false;
	}

	Con_DPrintf("optional download cache: skipping %s until %lld\n",
		filename, (long long)next_retry);
	return true;
}

/* Starts a fresh attempt. mirror_unchecked is captured here rather than when the
 * result is recorded, since a probe can finish while the server is replying. */
static void CL_OptionalDownloadCache_BeginAttempt(const char *filename, qboolean mirror_unchecked)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];

	CL_OptionalDownloadCache_ClearPending();
	if (!CL_DownloadNameIsLoc(filename) ||
		!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)))
	{
		return;
	}

	q_strlcpy(optional_download_pending.filename, filename, sizeof(optional_download_pending.filename));
	q_strlcpy(optional_download_pending.source, source, sizeof(optional_download_pending.source));
	optional_download_pending.web_result = WEB_DOWNLOAD_RESULT_NONE;
	optional_download_pending.mirror_unchecked = mirror_unchecked;
}

static void CL_OptionalDownloadCache_NoteWebFailure(const char *filename, web_download_result_t web_result)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];

	if (!CL_DownloadNameIsLoc(filename) ||
		(web_result != WEB_DOWNLOAD_RESULT_NOT_FOUND &&
		 web_result != WEB_DOWNLOAD_RESULT_TRANSIENT &&
		 web_result != WEB_DOWNLOAD_RESULT_INVALID))
	{
		return;
	}
	if (!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)))
		return;

	if (!CL_OptionalDownloadCache_PendingMatches(filename, source))
		optional_download_pending.mirror_unchecked = false;
	q_strlcpy(optional_download_pending.filename, filename, sizeof(optional_download_pending.filename));
	q_strlcpy(optional_download_pending.source, source, sizeof(optional_download_pending.source));
	optional_download_pending.web_result = web_result;
}

static com_negative_cache_result_t CL_OptionalDownloadCache_ResultForServerMissing(const char *filename, const char *source)
{
	if (CL_OptionalDownloadCache_PendingMatches(filename, source) &&
		(optional_download_pending.mirror_unchecked ||
		 optional_download_pending.web_result == WEB_DOWNLOAD_RESULT_TRANSIENT))
	{
		return COM_NEGATIVE_CACHE_TRANSIENT;
	}

	return COM_NEGATIVE_CACHE_MISSING;
}

static void CL_OptionalDownloadCache_RecordNoServerFallback(const char *filename)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];
	com_negative_cache_result_t result;

	if (!CL_DownloadNameIsLoc(filename) ||
		!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)) ||
		!CL_OptionalDownloadCache_PendingMatches(filename, source) ||
		optional_download_pending.web_result == WEB_DOWNLOAD_RESULT_NONE) // nothing was asked, so nothing was learned
	{
		return;
	}

	result = (!optional_download_pending.mirror_unchecked &&
		CL_WebDownloadResultIsPersistentMiss(optional_download_pending.web_result)) ?
		COM_NEGATIVE_CACHE_MISSING :
		COM_NEGATIVE_CACHE_TRANSIENT;
	CL_OptionalDownloadCache_Update(filename, source, result, time(NULL));
	CL_OptionalDownloadCache_ClearPendingIfMatch(filename, source);
}

static void CL_OptionalDownloadCache_RecordServerFailure(const char *filename,
	com_negative_cache_result_t server_result)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];
	com_negative_cache_result_t result;

	if (!CL_DownloadNameIsLoc(filename) ||
		!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)))
	{
		return;
	}

	result = (server_result == COM_NEGATIVE_CACHE_MISSING) ?
		CL_OptionalDownloadCache_ResultForServerMissing(filename, source) :
		COM_NEGATIVE_CACHE_TRANSIENT;
	CL_OptionalDownloadCache_Update(filename, source, result, time(NULL));
	CL_OptionalDownloadCache_ClearPendingIfMatch(filename, source);
}

static void CL_OptionalDownloadCache_RecordServerMissing(const char *filename)
{
	CL_OptionalDownloadCache_RecordServerFailure(filename,
		COM_NEGATIVE_CACHE_MISSING);
}

static void CL_OptionalDownloadCache_RecordServerTransient(const char *filename)
{
	CL_OptionalDownloadCache_RecordServerFailure(filename,
		COM_NEGATIVE_CACHE_TRANSIENT);
}

static void CL_OptionalDownloadCache_RecordCurrentServerTransient(void)
{
	if (cls.download.active && CL_DownloadNameIsLoc(cls.download.current))
		CL_OptionalDownloadCache_RecordServerTransient(cls.download.current);
}

static void CL_OptionalDownloadCache_RemoveCurrent(const char *filename)
{
	char source[OPTIONAL_DOWNLOAD_CACHE_MAX_SOURCE];

	if (!CL_DownloadNameIsLoc(filename) ||
		!CL_OptionalDownloadCache_SourceKey(source, sizeof(source)))
	{
		return;
	}

	COM_NegativeCache_Remove(&optional_download_cache,
		&optional_download_cache_config, filename, source);
	COM_NegativeCache_SaveIfDirty(&optional_download_cache,
		&optional_download_cache_config);
	CL_OptionalDownloadCache_ClearPendingIfMatch(filename, source);
}

static void CL_DownloadAddMapDesc(const char *relative_path)
{
	if (!q_strcasecmp(COM_FileGetExtension(relative_path), "bsp"))
	{
		char mapname[MAX_QPATH];
		COM_StripExtension(COM_SkipPath(relative_path), mapname, sizeof(mapname));
		FileList_Add_MapDesc(mapname); // #mapdescriptions
	}
}

static void CL_DownloadReloadCurrentLoc(const char *relative_path)
{
	char current_loc[MAX_QPATH];

	if (!CL_DownloadNameIsLoc(relative_path) ||
		cls.state != ca_connected || cls.signon != SIGNONS || !cl.worldmodel ||
		!cl.mapname[0])
	{
		return;
	}

	if ((size_t)q_snprintf(current_loc, sizeof(current_loc),
		"locs/%s.loc", cl.mapname) >= sizeof(current_loc))
	{
		return;
	}

	if (!strcmp(relative_path, current_loc))
		LOC_LoadLocations();
}

/* Keeps the downloaded csprogs.dat only if it is byte-for-byte the module the
 * server advertised in *csprogs / *csprogssize; CL_LoadCSProgs repeats the
 * check, but nothing unverified should land under a hash name. */
static qboolean CL_FinalizeCSProgsDownload(const char *temp_path)
{
	char finalpath[MAX_OSPATH];
	FILE *f;
	long len;
	byte *data;
	unsigned int hash;
	qboolean ok = false;

	if ((size_t)q_snprintf(finalpath, sizeof(finalpath), "%s/%s", com_gamedir, cls.download.savename) >= sizeof(finalpath))
		return false;

	f = fopen(temp_path, "rb");
	if (!f)
		return false;
	if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) > 0 && len <= CL_CSPROGS_MAX_SIZE &&
		fseek(f, 0, SEEK_SET) == 0 &&
		(!cl_csprogs_expected_size || (unsigned long)len == cl_csprogs_expected_size))
	{
		data = (byte *) malloc((size_t)len);
		if (data)
		{
			if (fread(data, 1, (size_t)len, f) == (size_t)len)
			{
				hash = Com_BlockChecksum(data, (size_t)len);
				ok = (hash == cl_csprogs_expected_hash);
			}
			free(data);
		}
	}
	fclose(f);

	if (!ok)
	{
		Con_Warning("Downloaded %s does not match the server's *csprogs hash\n", CL_CSPROGS_DOWNLOAD_NAME);
		return false;
	}

	unlink(finalpath);
	if (rename(temp_path, finalpath) != 0)
	{
		Con_Warning("Failed to finalize download \"%s\" (%s)\n", finalpath, strerror(errno));
		return false;
	}
	COM_MarkLoadCacheStale();
	return true;
}

static qboolean CL_FinalizeDownloadFile(const char *relative_path, const char *temp_path)
{
	char finalpath[MAX_OSPATH];
	const char *extension;
	qboolean is_package;
	qboolean renameokay;
	int rename_errno;

	if (CL_DownloadIsCSProgs(relative_path))
		return CL_FinalizeCSProgsDownload(temp_path);

	if (!CL_DownloadNameIsValid(relative_path))
	{
		Con_Warning("Rejected downloaded filename \"%s\"\n", relative_path ? relative_path : "(null)");
		return false;
	}

    if ((size_t)q_snprintf(finalpath, sizeof(finalpath), "%s/%s", com_gamedir, relative_path) >= sizeof(finalpath))
    {
        Con_Warning("Download path too long for \"%s\"\n", relative_path);
        return false;
    }

	extension = COM_FileGetExtension(relative_path);
	is_package = COM_IsPackageExtension(extension) && COM_DownloadPackageNameOkay(relative_path);
	renameokay = false;
	rename_errno = 0;

	if (is_package)
		COM_RemoveDownloadedPackage(relative_path);

	if (rename(temp_path, finalpath) == 0)
		renameokay = true;
	else
	{
		unlink(finalpath);
		if (rename(temp_path, finalpath) == 0)
			renameokay = true;
		else
			rename_errno = errno;
	}

	if (!renameokay)
	{
		if (is_package && (Sys_FileType(finalpath) & FS_ENT_FILE))
			COM_AddDownloadedPackage(relative_path);
		Con_Warning("Failed to finalize download \"%s\" (%s)\n", finalpath, strerror(rename_errno));
		return false;
	}

	COM_MarkLoadCacheStale();

	if (is_package)
		COM_AddDownloadedPackage(relative_path);

	CL_DownloadAddMapDesc(relative_path);
	CL_OptionalDownloadCache_RemoveCurrent(relative_path);
	CL_DownloadReloadCurrentLoc(relative_path);
	return true;
}

/*
=================
CL_CopyFromOtherGameDir -- woods #siblingcopy

Before downloading a file the current game can't see, look for it as a loose
file in another game directory and copy it over.  The web mirrors only match by
name too, so a same-named copy is no less trustworthy than a fresh download.
Limited to map, lit, loc, skybox files and paks/ctf.pak: progs, sounds and skins are
routinely overridden per mod, so borrowing those would be wrong.
=================
*/
static qboolean CL_SiblingCopyPathAllowed(const char *relpath)
{
	const char *ext = COM_FileGetExtension(relpath);

	/* The one package CL_CheckDownload fetches on its own (see progs/star.mdl). */
	if (!q_strcasecmp(relpath, "paks/ctf.pak"))
		return true;
	if (!q_strncasecmp(relpath, "maps/", 5))
		return !q_strcasecmp(ext, "bsp") || !q_strcasecmp(ext, "lit");
	/* Same formats the mirrors serve; COM_DownloadNameOkay rejects the rest. */
	if (!q_strncasecmp(relpath, "gfx/env/", 8))
		return !q_strcasecmp(ext, "tga") || !q_strcasecmp(ext, "png") ||
			!q_strcasecmp(ext, "jpg") || !q_strcasecmp(ext, "dds");
	return CL_DownloadNameIsLoc(relpath);
}

qboolean CL_CopyFromOtherGameDir(const char *relpath)
{
	static byte buffer[64 * 1024];
	char source[MAX_OSPATH];
	char companion[MAX_QPATH];
	const char *ext;
	char temp[MAX_OSPATH];
	char sourcegame[MAX_OSPATH];
	size_t relpath_len, source_len, count, total = 0;
	FILE *in, *out;
	qboolean ok = true;

	/* Shareware never resolves loose files under subdirectories, so a copy
	 * would stay invisible and get repeated on every signon poll. */
	if (!registered.value)
		return false;
	if (!relpath || !CL_SiblingCopyPathAllowed(relpath) || !CL_DownloadNameIsValid(relpath))
		return false;

	/* A .lit only matches lighting from the same build of the map.  The .lit
	 * is fetched first and must sit beside a .bsp; the .bsp then prefers a
	 * directory that also has the .lit, so both land from the same mod. */
	companion[0] = '\0';
	ext = COM_FileGetExtension(relpath);
	if (!q_strncasecmp(relpath, "maps/", 5) &&
		(!q_strcasecmp(ext, "lit") || !q_strcasecmp(ext, "bsp")))
	{
		size_t baselen = (size_t)(ext - relpath);

		if (baselen + 4 > sizeof(companion))
			return false;
		memcpy(companion, relpath, baselen);
		q_strlcpy(companion + baselen, q_strcasecmp(ext, "lit") ? "lit" : "bsp",
			sizeof(companion) - baselen);
	}

	if (!COM_FindLooseFileInOtherGameDirs(relpath, companion[0] ? companion : NULL,
		source, sizeof(source)))
	{
		/* A .bsp without a .lit anywhere is still fine on its own. */
		if (q_strcasecmp(ext, "bsp") ||
			!COM_FindLooseFileInOtherGameDirs(relpath, NULL, source, sizeof(source)))
			return false;
	}
	/* COM_LoadPackFile Sys_Errors on a damaged package; refuse it here. */
	if (COM_IsPackageExtension(ext) && !COM_PackFileHeaderOkay(source))
	{
		Con_DPrintf("Not copying damaged package %s\n", source);
		return false;
	}
	if ((size_t)q_snprintf(temp, sizeof(temp), "%s/%s.tmp", com_gamedir, relpath) >= sizeof(temp))
		return false;

	in = fopen(source, "rb");
	if (!in)
		return false;
	COM_CreatePath(temp);
	out = fopen(temp, "wb");
	if (!out)
	{
		fclose(in);
		return false;
	}

	while ((count = fread(buffer, 1, sizeof(buffer), in)) > 0)
	{
		if (fwrite(buffer, 1, count, out) != count)
		{
			ok = false;
			break;
		}
		total += count;
	}
	if (ferror(in) || total == 0)
		ok = false;
	fclose(in);
	if (fclose(out) != 0)
		ok = false;

	if (!ok || !CL_FinalizeDownloadFile(relpath, temp))
	{
		unlink(temp);
		Con_DPrintf("Couldn't copy %s from %s, downloading instead\n", relpath, source);
		return false;
	}

	/* source is "<root>/<game>/<relpath>"; report just <game>. */
	q_strlcpy(sourcegame, source, sizeof(sourcegame));
	relpath_len = strlen(relpath);
	source_len = strlen(sourcegame);
	if (source_len > relpath_len + 1)
		sourcegame[source_len - relpath_len - 1] = '\0';
	Con_Printf("Copied ^m%s^m from %s\n", COM_SkipPath(relpath), COM_SkipPath(sourcegame));
	return true;
}

static qboolean DL_SendDownloadCommand(const char *command)
{
	size_t needed;

	if (cls.state != ca_connected)
		return false;
	needed = 1 + strlen(command) + 1;
	if (cls.message.cursize > cls.message.maxsize)
		return false;
	if (needed > (size_t)(cls.message.maxsize - cls.message.cursize))
		return false;

	MSG_WriteByte(&cls.message, clc_stringcmd);
	MSG_WriteString(&cls.message, command);
	return true;
}

static qboolean DL_SendLegacyDownloadAck(unsigned int start, unsigned int size)
{
	if (cls.state != ca_connected)
		return false;
	if (cls.message.cursize > cls.message.maxsize)
		return false;
	if (cls.message.cursize > cls.message.maxsize - DL_LEGACY_HEADER_SIZE)
		return false;

	MSG_WriteByte(&cls.message, clcdp_ackdownloaddata);
	MSG_WriteLong(&cls.message, start);
	MSG_WriteShort(&cls.message, size);
	return true;
}

static qboolean DL_WriteNextDownloadChunk(sizebuf_t *message, unsigned int chunk)
{
	char command[64];
	size_t needed;

	q_snprintf(command, sizeof(command), "nextdl %u %.1f 0\n", chunk, cls.download.percent);
	needed = 1 + strlen(command) + 1;
	if (message->cursize > message->maxsize)
		return false;
	if (needed > (size_t)(message->maxsize - message->cursize))
		return false;
	MSG_WriteByte(message, clc_stringcmd);
	MSG_WriteString(message, command);
	return true;
}

static dlblock_t *DL_NewBlock(unsigned int start, unsigned int end, dlblock_state_t state)
{
	dlblock_t *b = (dlblock_t *)Z_Malloc((int)sizeof(*b));

	b->start = start;
	b->end = end;
	b->state = state;
	b->requesttime = 0;
	b->requests = 0;
	b->requestseq = 0;
	b->later_acks = 0;
	b->next = NULL;
	return b;
}

static qboolean DL_FileLengthExact(FILE *f, unsigned int size)
{
	long len, oldpos = ftell(f);

	if (oldpos < 0 || fseek(f, 0, SEEK_END) != 0)
		return false;
	len = ftell(f);
	if (fseek(f, oldpos, SEEK_SET) != 0)
		return false;
	return len >= 0 && (unsigned long)len == size;
}

static qboolean DL_ParseUnsigned(const char *s, unsigned int *out)
{
	unsigned long value;
	char *end;

	if (!s || !*s || !out)
		return false;

	errno = 0;
	value = strtoul(s, &end, 0);
	if (errno == ERANGE || end == s || *end || value > UINT_MAX)
		return false;

	*out = (unsigned int)value;
	return true;
}

static unsigned int DL_PeekLong(int pos)
{
	return (unsigned int)net_message.data[pos] |
		((unsigned int)net_message.data[pos + 1] << 8) |
		((unsigned int)net_message.data[pos + 2] << 16) |
		((unsigned int)net_message.data[pos + 3] << 24);
}

static void CL_Download_Sequence_f(void)
{
	unsigned int sequence;

	/* Sent reliably immediately before the chunked start. Older servers omit
	 * this optional marker; older clients ignore it as a stufftext comment. */
	if (Cmd_Argc() != 3 || !cls.download.active || !cls.download.chunked ||
		cls.download.file || strcmp(Cmd_Argv(2), cls.download.current) ||
		!DL_ParseUnsigned(Cmd_Argv(1), &sequence))
	{
		Con_DPrintf("Ignoring download sequence marker: invalid state, filename or sequence\n");
		return;
	}
	cls.download.chunksequence = sequence;
	cls.download.chunksequence_valid = true;
}

static qboolean DL_LooksLikeChunkedStart(int pos)
{
	unsigned int sizeword;
	int namepos, end;

	if (pos + 8 >= net_message.cursize ||
		DL_PeekLong(pos) != 0xffffffffu)
		return false;

	sizeword = DL_PeekLong(pos + 4);
	if (sizeword == 0x80000000u)
	{
		unsigned int low, high;

		if (pos + 16 >= net_message.cursize)
			return false;
		low = DL_PeekLong(pos + 8);
		high = DL_PeekLong(pos + 12);
		if (high != 0 || low > 0x7fffffffu)
			return false;
		namepos = pos + 16;
	}
	else
	{
		if (sizeword > 0x7fffffffu && sizeword < 0xfffffff0u)
			return false;
		namepos = pos + 8;
	}

	for (end = namepos; end < net_message.cursize && net_message.data[end]; end++)
		;
	if (end >= net_message.cursize)
		return false;
	if (!net_message.data[namepos])
		return sizeword & 0x80000000u;
	return !cls.download.current[0] ||
		!strcmp((char *)&net_message.data[namepos], cls.download.current);
}

static qboolean DL_ChunkExpected(unsigned int chunk)
{
	unsigned int start, end, maxchunk;
	dlblock_t *b;

	if (!cls.download.active || !cls.download.chunked ||
		!cls.download.file || !cls.download.size)
		return false;

	maxchunk = (cls.download.size - 1) / DLBLOCKSIZE;
	if (chunk > maxchunk)
		return false;

	start = chunk * DLBLOCKSIZE;
	end = start + DLBLOCKSIZE;
	if (end > cls.download.size)
		end = cls.download.size;

	for (b = cls.download.dlblocks; b; b = b->next)
	{
		if (b->start >= end)
			break;
		if (start < b->end && end > b->start)
			return true;
	}
	return false;
}

static void DL_ClearChunkedState(qboolean delete_temp)
{
	if (cls.download.file)
	{
		fclose(cls.download.file);
		cls.download.file = NULL;
	}
	if (delete_temp)
		unlink(cls.download.temp);
	DL_FreeBlocks();
	cls.download.active = false;
	cls.download.chunked = false;
	cls.download.size = 0;
	cls.download.chunksequence_valid = false;
	cls.download.completedbytes = 0;
	cls.download.ratebytes = 0;
	cls.download.rate = 0;
	cls.download.ratetime = 0;
	cls.download.chunkedstaleuntil = 0;
	cls.download.percent = -1.0f;
	cls.download.savename[0] = '\0';
}

static void DL_AbortChunked(qboolean tellserver)
{
	qboolean drain_stale = cls.download.chunked;

	if (tellserver)
		DL_SendDownloadCommand("nextdl -1 100 0\n");
	DL_ClearChunkedState(true);
	if (drain_stale)
		cls.download.chunkedstaleuntil = realtime + 2.0;
}

static void DL_FinishChunked(void)
{
	qboolean finalized = false;

	DL_SendDownloadCommand("nextdl -1 100 0\n");

	if (!cls.download.file)
	{
		Con_Warning("Download of %s failed size verification\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		DL_ClearChunkedState(true);
		cls.download.chunkedstaleuntil = realtime + 2.0;
		return;
	}

	if (cls.download.dlblocks || cls.download.completedbytes != cls.download.size)
	{
		Con_Warning("Download of %s failed block completion verification\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		DL_ClearChunkedState(true);
		cls.download.chunkedstaleuntil = realtime + 2.0;
		return;
	}

	fflush(cls.download.file);
	if (!DL_FileLengthExact(cls.download.file, cls.download.size))
	{
		Con_Warning("Download of %s failed size verification\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		DL_ClearChunkedState(true);
		cls.download.chunkedstaleuntil = realtime + 2.0;
		return;
	}

	fclose(cls.download.file);
	cls.download.file = NULL;
	DL_FreeBlocks();

	if (CL_FinalizeDownloadFile(cls.download.current, cls.download.temp))
	{
		char sizeStr[32];
		CL_AsyncDownload_FormatSize((long)cls.download.size, sizeStr, sizeof(sizeStr));
		Con_SafePrintf("Downloaded %s (%s)\n", cls.download.current, sizeStr);
		finalized = true;
	}
	else
	{
		Con_Warning("Download of %s failed\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		unlink(cls.download.temp);
	}

	cls.download.active = false;
	cls.download.chunked = false;
	cls.download.savename[0] = '\0';
	cls.download.completedbytes = 0;
	cls.download.chunkedstaleuntil = realtime + 2.0;
	cls.download.percent = finalized ? 100.0f : -1.0f;
}

qboolean CL_Download_ShouldParseChunked(void)
{
	const int stride = 1 + 4 + DLBLOCKSIZE;
	unsigned int firstnum;
	int start, remaining, pos;
	qboolean chunkdata;

	if (!(cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS))
		return false;

	/* svc_download shares opcode 41 with svc_fog. Only claim it when the
	 * surrounding packet shape matches chunked-download framing. */
	start = msg_readcount - 1;
	remaining = net_message.cursize - start;
	if (start < 0)
		return false;

	chunkdata = remaining >= stride && !(remaining % stride);
	for (pos = start; chunkdata && pos < net_message.cursize; pos += stride)
	{
		unsigned int chunknum;

		if (net_message.data[pos] != svc_download)
		{
			chunkdata = false;
			break;
		}
		chunknum = (unsigned int)net_message.data[pos + 1] |
			((unsigned int)net_message.data[pos + 2] << 8) |
			((unsigned int)net_message.data[pos + 3] << 16) |
			((unsigned int)net_message.data[pos + 4] << 24);
		if (chunknum & 0x80000000u)
		{
			chunkdata = false;
			break;
		}
	}

	if (cls.download.active && cls.download.chunked)
	{
		if (msg_readcount + 4 <= net_message.cursize)
		{
			firstnum = DL_PeekLong(msg_readcount);
			if (firstnum == 0xffffffffu &&
				DL_LooksLikeChunkedStart(msg_readcount))
				return true;
			if (!(firstnum & 0x80000000u) &&
				remaining >= stride &&
				DL_ChunkExpected(firstnum))
				return true;
		}
		return chunkdata;
	}

	return cls.download.chunkedstaleuntil > realtime && chunkdata;
}

static unsigned int DL_MarkBlockReceived(unsigned int start, unsigned int end)
{
	dlblock_t *b = cls.download.dlblocks;
	dlblock_t *prev = NULL;
	unsigned int credited = 0;

	while (b)
	{
		dlblock_t *next = b->next;
		unsigned int overlap_start, overlap_end;

		if (end <= b->start)
			break;
		if (start >= b->end)
		{
			prev = b;
			b = next;
			continue;
		}

		overlap_start = start > b->start ? start : b->start;
		overlap_end = end < b->end ? end : b->end;
		if (overlap_end > overlap_start)
			credited += overlap_end - overlap_start;

		if (start <= b->start && end >= b->end)
		{
			if (prev)
				prev->next = next;
			else
				cls.download.dlblocks = next;
			Z_Free(b);
			b = next;
			continue;
		}
		if (start <= b->start)
		{
			b->start = end;
			b->state = DLB_MISSING;
			b->requesttime = 0;
			prev = b;
			b = next;
			continue;
		}
		if (end >= b->end)
		{
			b->end = start;
			b->state = DLB_MISSING;
			b->requesttime = 0;
			prev = b;
			b = next;
			continue;
		}

		{
			dlblock_t *tail = DL_NewBlock(end, b->end, DLB_MISSING);
			tail->next = b->next;
			b->end = start;
			b->state = DLB_MISSING;
			b->requesttime = 0;
			b->next = tail;
			prev = tail;
			b = next;
		}
	}

	return credited;
}

static void DL_InitChunkedPacing(void)
{
	/* Keep RTT estimates and transport fallback for this connection, but start
	 * each file with a small window rather than bursting the previous one. */
	cls.download.chunkwindow = 8;
	cls.download.chunkthreshold = 64;
	cls.download.chunkcredit = 8;
	cls.download.chunkcredit_time = realtime;
	cls.download.chunkloss_time = realtime;
	cls.download.chunkprogress_time = 0;	//start the stall timer with the first request.
	cls.download.chunkrequestseq = 0;
}

static void DLC_RequestDownloadChunks(void)
{
	enum { MAX_PENDING_CHUNKS = DL_MAX_CHUNK_QUEUE, MAX_REQUESTS = 32, FAST_RETRANSMIT_GAP = 4 };
	byte data[1024];
	sizebuf_t message;
	double retry_delay, fast_delay = 0.0;
	double elapsed, pace_rtt;
	dlblock_t *b, *missing = NULL;
	int pending = 0, requests = 0;
	qboolean loss = false, fallback = false;

	if (cls.state != ca_connected || cls.demoplayback || !cls.netcon ||
		!cls.download.active || !cls.download.chunked || !cls.download.file)
		return;

	/* Pace by elapsed time, not render FPS. The window limits outstanding
	 * requests; credit limits how quickly we refill it after a burst of replies. */
	memset(&message, 0, sizeof(message));
	message.data = data;
	message.maxsize = sizeof(data);
	retry_delay = cls.download.chunkrtt > 0
		? CLAMP(0.25, cls.download.chunkrtt + 4 * cls.download.chunkrttvar, 2.0)
		: 1.0;
	if (!cls.download.chunkreliable && cls.download.chunkrtt > 0)
	{
		/* Require both several later-requested replies and an RTT+reorder age
		 * margin before fast-retransmitting so mild server reordering does not
		 * trigger spurious resends. Keep the 250 ms timeout floor intact. */
		double reorder = CLAMP(0.025, 0.25 * cls.download.chunkrtt + cls.download.chunkrttvar, 0.15);
		fast_delay = q_min(retry_delay, cls.download.chunkrtt + reorder);
	}
	pace_rtt = cls.download.chunkrtt > 0 ? q_max(0.01, cls.download.chunkrtt) : 0.05;
	elapsed = CLAMP(0.0, realtime - cls.download.chunkcredit_time, 0.25);
	cls.download.chunkcredit_time = realtime;
	cls.download.chunkcredit = q_min(q_min(cls.download.chunkwindow, MAX_REQUESTS),
		cls.download.chunkcredit + elapsed * cls.download.chunkwindow / pace_rtt);

	for (b = cls.download.dlblocks; b; b = b->next)
	{
		if (b->state == DLB_PENDING)
		{
			if (!cls.download.chunkreliable && !cls.download.chunkunreliable_ok &&
				realtime - cls.download.chunkprogress_time >= 5.0)
			{
				/* Try the reliable stream if the unreliable request path has never
				 * worked on this connection. Later outages should not select it. */
				cls.download.chunkreliable = fallback = true;
				cls.download.chunkwindow = cls.download.chunkcredit = 8;
				Con_Printf("Download stalled; switching to reliable chunk requests\n");
			}
			/* Back off repeated losses, including a completely lost request
			 * batch. A delayed retransmission cannot supply a reliable RTT.
			 * Fast retransmit handles transient losses; once retries reach the
			 * cap on the same chunk, fall back to the exponential timeout. */
			unsigned int backoff = b->requests > 1 ? q_min(b->requests - 1, 3u) : 0;
			double delay = q_min(2.0, retry_delay * (1u << backoff));
			qboolean fast_loss = !fallback && fast_delay > 0.0 && b->requests < 4 &&
				b->later_acks >= FAST_RETRANSMIT_GAP &&
				realtime - b->requesttime >= fast_delay;
			if (fallback || fast_loss || realtime - b->requesttime >= delay)
			{
				if (!fallback)
					loss = true;
				b->state = DLB_MISSING;
				b->requesttime = 0;
				b->later_acks = 0;
			}
			else
				pending++;
		}
		if (!missing && b->state == DLB_MISSING)
			missing = b;
	}

	/* Reduce once per recovery interval, not once per lost chunk in a batch. */
	if (loss && realtime >= cls.download.chunkloss_time)
	{
		cls.download.chunkwindow = q_max(4.0, cls.download.chunkwindow * 0.75);
		cls.download.chunkthreshold = cls.download.chunkwindow;
		cls.download.chunkcredit = q_min(cls.download.chunkcredit, cls.download.chunkwindow);
		cls.download.chunkloss_time = realtime + q_max(1.0, retry_delay);
	}

	/* Batch up to eight requests in the stop-and-wait reliable stream, with at
	 * most eight outstanding. Allow the signon nop queued by connection setup
	 * or Host_Frame, but not retries behind other commands or a blocked stream. */
	if (cls.download.chunkreliable &&
		((cls.message.cursize && !(cls.message.cursize == 1 && cls.message.data[0] == clc_nop)) ||
		 !NET_CanSendMessage(cls.netcon)))
		return;
	for (b = missing;
		b && pending < q_min(cls.download.chunkreliable ? 8 : MAX_PENDING_CHUNKS, (int)cls.download.chunkwindow) &&
		requests < (cls.download.chunkreliable ? 8 : MAX_REQUESTS) && cls.download.chunkcredit >= 1; b = b->next)
	{
		unsigned int chunk, chunk_end;

		if (b->state != DLB_MISSING)
			continue;

		chunk = b->start / DLBLOCKSIZE;
		chunk_end = (chunk + 1) * DLBLOCKSIZE;
		if (chunk_end > cls.download.size)
			chunk_end = cls.download.size;

		if (b->end > chunk_end)
		{
			dlblock_t *tail = DL_NewBlock(chunk_end, b->end, DLB_MISSING);
			tail->next = b->next;
			b->next = tail;
			b->end = chunk_end;
		}

		if (!DL_WriteNextDownloadChunk(cls.download.chunkreliable ? &cls.message : &message, chunk))
			break;

		b->state = DLB_PENDING;
		b->requesttime = realtime;
		b->requestseq = ++cls.download.chunkrequestseq;
		b->later_acks = 0;
		if (!cls.download.chunkprogress_time)
			cls.download.chunkprogress_time = realtime;
		if (b->requests < 4)
			b->requests++;
		pending++;
		requests++;
		cls.download.chunkcredit -= 1;
	}

	if (message.cursize && NET_SendUnreliableMessage(cls.netcon, &message) == -1)
		Host_Error("DLC_RequestDownloadChunks: lost server connection");
}

static void DL_RecordChunkRTT(unsigned int offset)
{
	dlblock_t *b;

	for (b = cls.download.dlblocks; b; b = b->next)
	{
		if (b->start > offset)
			break;
		if (b->start == offset && b->state == DLB_PENDING)
		{
			double sample = realtime - b->requesttime;
			if (b->requests != 1)
				return;	//the reply could belong to an earlier request.
			if (b->requestseq)
			{
				dlblock_t *p;
				for (p = cls.download.dlblocks; p; p = p->next)
					if (p->state == DLB_PENDING && p->requestseq && p->requestseq < b->requestseq)
						p->later_acks++;
			}
			if (sample <= 0)
				return;
			if (cls.download.chunkrtt <= 0)
			{
				cls.download.chunkrtt = sample;
				cls.download.chunkrttvar = sample / 2;
			}
			else
			{
				cls.download.chunkrttvar += 0.25 *
					(fabs(sample - cls.download.chunkrtt) - cls.download.chunkrttvar);
				cls.download.chunkrtt += 0.125 * (sample - cls.download.chunkrtt);
			}
			/* Let an old minimum approach the smoothed RTT with a ten-second
			 * time constant. This ages low outliers and path changes across files
			 * without making the rate of adaptation depend on the ACK count. */
			if (cls.download.chunkrttmin > 0)
				cls.download.chunkrttmin += (cls.download.chunkrtt - cls.download.chunkrttmin) *
					(1 - exp(-q_max(0.0, realtime - cls.download.chunkrttmin_time) / 10.0));
			if (cls.download.chunkrttmin <= 0 || sample < cls.download.chunkrttmin)
				cls.download.chunkrttmin = sample;
			cls.download.chunkrttmin_time = realtime;
			/* Stop growing into a standing queue. The additive increase is
			 * deliberately four chunks per RTT: one roughly halved throughput
			 * in the lossy-transfer test. Retransmissions never grow the window. */
			if (cls.download.chunkrtt <= 2 * cls.download.chunkrttmin)
				cls.download.chunkwindow = q_min((double)DL_MAX_CHUNK_QUEUE, cls.download.chunkwindow +
					(cls.download.chunkwindow < cls.download.chunkthreshold ? 1 : 4 / cls.download.chunkwindow));
			return;
		}
	}
}

static qboolean CL_EncodeDownloadPath(const char *path, char *encoded, size_t size)
{
	const unsigned char *p;
	size_t length = 0;
	const char *hex = "0123456789ABCDEF";
	for (p = (const unsigned char *)path; *p; ++p)
	{
		qboolean plain = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			(*p >= '0' && *p <= '9') || strchr("-._~/", *p);
		if (length + (plain ? 1 : 3) >= size)
			return false;
		if (plain)
			encoded[length++] = *p;
		else
		{
			encoded[length++] = '%';
			encoded[length++] = hex[*p >> 4];
			encoded[length++] = hex[*p & 15];
		}
	}
	if (length >= size)
		return false;
	encoded[length] = 0;
	return true;
}

static qboolean CL_BuildDownloadUrl(const char* url, const char* filename, qboolean is_skybox, char* full_url, size_t full_url_size)
{
	int full_url_len = -1;
	const char* skipped_path;

	if (!url || !url[0] || !filename || !filename[0] || !full_url || full_url_size == 0)
		return false;

	skipped_path = COM_SkipPath(filename);

	if (IsGithubRepoPath(url))
	{
		char normalized_url[MAX_URLPATH];
		char repo_base[MAX_URLPATH];

		if (!NormalizeGithubRepoPath(url, normalized_url, sizeof(normalized_url)))
			return false;

		if ((size_t)q_snprintf(repo_base, sizeof(repo_base),
			"https://raw.githubusercontent.com/%s/", normalized_url) >= sizeof(repo_base))
			return false;

		if (is_skybox && !strncmp(filename, "gfx/env/", 8))
		{
			full_url_len = q_snprintf(full_url, full_url_size,
				"%sgfx/env/%s", repo_base, filename + 8);
		}
		else if (!strncmp(filename, "maps/", 5))
		{
			const char* base = COM_SkipPath(filename);
			char directory[5];

			if (isdigit((unsigned char)base[0]))
				strcpy(directory, "0-9/");
			else {
				directory[0] = (char)toupper((unsigned char)base[0]);
				directory[1] = '/';
				directory[2] = '\0';
			}

			full_url_len = q_snprintf(full_url, full_url_size,
				"%smaps/%s%s", repo_base, directory, base);
		}
		else
		{
			full_url_len = q_snprintf(full_url, full_url_size,
				"%s%s", repo_base, filename);
		}
	}
	else if (strstr(url, "github.io") && !strncmp(filename, "maps/", 5))
	{
		const char *githubio_host = url;
		char directory[5];

		if (!strncmp(githubio_host, "https://", 8))
			githubio_host += 8;
		else if (!strncmp(githubio_host, "http://", 7))
			githubio_host += 7;

		if (isdigit((unsigned char)skipped_path[0]))
		{
			strcpy(directory, "0-9/");
		}
		else {
			directory[0] = toupper((unsigned char)skipped_path[0]);
			directory[1] = '/';
			directory[2] = '\0';
		}

		full_url_len = q_snprintf(full_url, full_url_size, "https://%s%smaps/%s/%s",
			githubio_host, CL_DownloadUrlPathSeparator(githubio_host), directory, skipped_path);
	}
	else if (strstr(url, "maps.quakeworld.nu"))
	{
		char encoded[MAX_URLPATH];
		if (!CL_EncodeDownloadPath(!q_strcasecmp(COM_FileGetExtension(filename), "loc") ? filename : skipped_path,
			encoded, sizeof(encoded)))
			return false;
		if (!q_strcasecmp(COM_FileGetExtension(filename), "loc"))
			full_url_len = q_snprintf(full_url, full_url_size, "https://%s/%s", "maps.quakeworld.nu", encoded);
		else
			full_url_len = q_snprintf(full_url, full_url_size, "https://%s/%s", "maps.quakeworld.nu/all", encoded);
	}
	else if (strstr(url, "://"))
		full_url_len = q_snprintf(full_url, full_url_size, "%s%s%s",
			url, CL_DownloadUrlPathSeparator(url), filename);
	else
		full_url_len = q_snprintf(full_url, full_url_size, "https://%s%s%s",
			url, CL_DownloadUrlPathSeparator(url), filename);

	return full_url_len >= 0 && (size_t)full_url_len < full_url_size;
}

static void CL_CurlSetDownloadOptions(CURL *curl)
{
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, ENGINE_NAME_AND_VER);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if CURL_AT_LEAST_VERSION(7, 85, 0)
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
}

static void CL_SetWebDownloadResult(web_download_result_t *result_out, web_download_result_t result)
{
	if (result_out)
		*result_out = result;
}

static qboolean CL_AsyncDownload_EnsureMutex(void)
{
	if (async_download_mutex)
		return true;

	async_download_mutex = SDL_CreateMutex();
	if (!async_download_mutex)
	{
		Con_Printf("Unable to initialize download worker mutex: %s\n", SDL_GetError());
		return false;
	}

	return true;
}

static qboolean CL_AsyncDownload_IsActive(void)
{
	qboolean active = false;

	if (!async_download_mutex)
		return false;

	SDL_LockMutex(async_download_mutex);
	active = async_download.active;
	SDL_UnlockMutex(async_download_mutex);

	return active;
}

static void CL_AsyncDownload_FormatSize(long bytes, char *out, size_t outsize)
{
	float kb = BYTES_TO_KB(bytes);
	float mb = BYTES_TO_MB(bytes);

	if (mb >= 1.0f)
		q_snprintf(out, outsize, "%.2f mb", mb);
	else if (kb >= 1.0f)
		q_snprintf(out, outsize, "%ld kb", (long)kb);
	else
		q_snprintf(out, outsize, "%ld bytes", bytes);
}

static void CL_AsyncDownload_PrintProgress(const char *filename, const char *source_url, const char *display_name, double received, double total)
{
	char source_limited[21];
	const char *source;

	if (!filename || !filename[0])
		return;
	if (received <= 10000.0 || !strcmp(COM_FileGetExtension(filename), "loc"))
		return;
	if (async_download_last_progress_print > 0.0 &&
		realtime - async_download_last_progress_print < 0.5)
		return;

	async_download_last_progress_print = realtime;

	source = (display_name && display_name[0]) ? display_name : source_url;
	if (!source || !source[0])
		source = "web";
	q_strlcpy(source_limited, source, sizeof(source_limited));

	if (total > 0.0)
	{
		char sizeStr[32];
		int progress = (int)((received / total) * 100.0);

		if (progress < 0)
			progress = 0;
		else if (progress > 100)
			progress = 100;

		CL_AsyncDownload_FormatSize((long)total, sizeStr, sizeof(sizeStr));
		Con_Printf("DL %s (%s) %s ^m%d%%\r",
			COM_SkipPath(filename), source_limited, sizeStr, progress);
	}
	else
	{
		Con_Printf("DL %s (%s) %.0f kb\r",
			COM_SkipPath(filename), source_limited, BYTES_TO_KB(received));
	}
}

static size_t CL_AsyncDownload_WriteData(void* ptr, size_t size, size_t nmemb, void* stream)
{
	return fwrite(ptr, size, nmemb, (FILE *)stream) * size;
}

static int CL_AsyncDownload_ProgressCallback(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	(void)clientp;
	(void)ultotal;
	(void)ulnow;

	if (SDL_GetAtomicInt(&async_download.abort_requested))
		return 1;

	SDL_LockMutex(async_download_mutex);
	async_download.received = (double)dlnow;
	async_download.total = (double)dltotal;
	SDL_UnlockMutex(async_download_mutex);

	return 0;
}

static int CL_AsyncDownload_Thread(void *unused)
{
	char full_urls[2][MAX_URLPATH];
	char source_urls[2][MAX_URLPATH];
	char tmp_path[MAX_OSPATH];
	int url_count;
	int i;
	qboolean success = false;
	qboolean aborted = false;
	qboolean saw_transient = false;
	char error[128] = "";
	long file_size = 0;
	long response_code = 0;
	CURLcode curl_result = CURLE_OK;
	web_download_result_t result = WEB_DOWNLOAD_RESULT_NONE;
	int attempt_count = 0;
	int not_found_count = 0;

	(void)unused;

	SDL_LockMutex(async_download_mutex);
	url_count = async_download.url_count;
	for (i = 0; i < url_count && i < 2; i++)
	{
		q_strlcpy(full_urls[i], async_download.full_urls[i], sizeof(full_urls[i]));
		q_strlcpy(source_urls[i], async_download.source_urls[i], sizeof(source_urls[i]));
	}
	q_strlcpy(tmp_path, async_download.tmp_path, sizeof(tmp_path));
	SDL_UnlockMutex(async_download_mutex);

	for (i = 0; i < url_count && i < 2; i++)
	{
		FILE *fp;
		CURL *curl;
		qboolean write_failed;

		if (SDL_GetAtomicInt(&async_download.abort_requested))
		{
			aborted = true;
			q_strlcpy(error, "Download cancelled", sizeof(error));
			break;
		}

		SDL_LockMutex(async_download_mutex);
		async_download.current_url = i;
		async_download.received = 0.0;
		async_download.total = 0.0;
		async_download.file_size = 0;
		async_download.response_code = 0;
		async_download.curl_result = CURLE_OK;
		async_download.result = WEB_DOWNLOAD_RESULT_NONE;
		async_download.error[0] = '\0';
		SDL_UnlockMutex(async_download_mutex);

		fp = fopen(tmp_path, "wb");
		if (!fp)
		{
			q_snprintf(error, sizeof(error), "Unable to open temp file: %s", strerror(errno));
			result = WEB_DOWNLOAD_RESULT_TRANSIENT;
			saw_transient = true;
			break;
		}

		curl = curl_easy_init();
		if (!curl)
		{
			fclose(fp);
			unlink(tmp_path);
			q_strlcpy(error, "Unable to initialize curl", sizeof(error));
			result = WEB_DOWNLOAD_RESULT_TRANSIENT;
			saw_transient = true;
			break;
		}

		curl_easy_setopt(curl, CURLOPT_XFERINFODATA, NULL);
		curl_easy_setopt(curl, CURLOPT_URL, full_urls[i]);
		curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 1024L);
		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CL_AsyncDownload_WriteData);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CL_AsyncDownload_ProgressCallback);
		curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 0L);
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 500L);
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 10L);
		CL_CurlSetDownloadOptions(curl);

		curl_result = NET_CurlEasyPerform(curl);
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);

		write_failed = (fflush(fp) != 0 || ferror(fp));

		if (fseek(fp, 0, SEEK_END) == 0)
			file_size = ftell(fp);
		else
			file_size = 0;
		if (file_size < 0)
			file_size = 0;

		fclose(fp);
		curl_easy_cleanup(curl);

		if (write_failed && curl_result == CURLE_OK)
			curl_result = CURLE_WRITE_ERROR;

		if (SDL_GetAtomicInt(&async_download.abort_requested) || curl_result == CURLE_ABORTED_BY_CALLBACK)
		{
			aborted = true;
			q_strlcpy(error, "Download cancelled", sizeof(error));
			unlink(tmp_path);
			break;
		}

		attempt_count++;
		if (curl_result == CURLE_OK && response_code == 200)
		{
			success = true;
			result = WEB_DOWNLOAD_RESULT_SUCCESS;
			error[0] = '\0';
			break;
		}

		if (curl_result == CURLE_OK && (response_code == 404 || response_code == 410))
			not_found_count++;
		else
			saw_transient = true;

		unlink(tmp_path);
		if (curl_result != CURLE_OK)
			q_snprintf(error, sizeof(error), "%s: %s", source_urls[i], curl_easy_strerror(curl_result));
		else
			q_snprintf(error, sizeof(error), "%s: HTTP %ld", source_urls[i], response_code);
	}

	if (!success)
	{
		if (aborted)
			result = WEB_DOWNLOAD_RESULT_NONE;
		else if (attempt_count > 0 && not_found_count == attempt_count && !saw_transient)
			result = WEB_DOWNLOAD_RESULT_NOT_FOUND;
		else if (attempt_count > 0 || saw_transient)
			result = WEB_DOWNLOAD_RESULT_TRANSIENT;
	}

	SDL_LockMutex(async_download_mutex);
	async_download.done = true;
	async_download.success = success;
	async_download.aborted = aborted;
	async_download.file_size = file_size;
	async_download.response_code = response_code;
	async_download.curl_result = curl_result;
	async_download.result = result;
	q_strlcpy(async_download.error, error, sizeof(async_download.error));
	SDL_UnlockMutex(async_download_mutex);

	return 0;
}

static qboolean CL_AsyncDownload_Start(const char *filename, const char **urls, int url_count, qboolean is_skybox, const char *display_name, qboolean auto_download, qboolean optional_download, web_download_result_t *result_out)
{
	char tmp_path[MAX_OSPATH];
	char full_urls[2][MAX_URLPATH];
	char source_urls[2][MAX_URLPATH];
	int i, count = 0;
	qboolean saw_invalid_url = false;
	SDL_Thread *thread;

	CL_SetWebDownloadResult(result_out, WEB_DOWNLOAD_RESULT_NONE);

	if (!filename || !filename[0] || !urls || url_count <= 0)
		return false;

	if (!CL_AsyncDownload_EnsureMutex())
	{
		CL_SetWebDownloadResult(result_out, WEB_DOWNLOAD_RESULT_TRANSIENT);
		return false;
	}

	if (CL_AsyncDownload_IsActive() || cls.download.active || curl_download_active)
	{
		if (!is_skybox)
			Con_Printf("A download is already active\n");
		return false;
	}

	if ((size_t)q_snprintf(tmp_path, sizeof(tmp_path), "%s/%s.tmp", com_gamedir, filename) >= sizeof(tmp_path))
	{
		Con_Printf("Download path too long\n");
		CL_SetWebDownloadResult(result_out, WEB_DOWNLOAD_RESULT_INVALID);
		return false;
	}

	for (i = 0; i < url_count && count < 2; i++)
	{
		if (!urls[i] || !urls[i][0])
			continue;
		if (!CL_BuildDownloadUrl(urls[i], filename, is_skybox, full_urls[count], sizeof(full_urls[count])))
		{
			Con_DPrintf("Download URL is invalid or too long: %s\n", urls[i]);
			saw_invalid_url = true;
			continue;
		}
		q_strlcpy(source_urls[count], urls[i], sizeof(source_urls[count]));
		count++;
	}

	if (count <= 0)
	{
		Con_Printf("No usable download URLs are configured\n");
		if (saw_invalid_url)
			CL_SetWebDownloadResult(result_out, WEB_DOWNLOAD_RESULT_INVALID);
		return false;
	}

	COM_CreatePath(tmp_path);

	SDL_LockMutex(async_download_mutex);
	memset(&async_download, 0, sizeof(async_download));
	async_download.active = true;
	async_download.url_count = count;
	async_download.current_url = 0;
	async_download.is_auto = auto_download;
	async_download.is_optional = optional_download;
	async_download.is_skybox = is_skybox;
	q_strlcpy(async_download.filename, filename, sizeof(async_download.filename));
	q_strlcpy(async_download.tmp_path, tmp_path, sizeof(async_download.tmp_path));
	if (display_name)
		q_strlcpy(async_download.display_name, display_name, sizeof(async_download.display_name));
	for (i = 0; i < count; i++)
	{
		q_strlcpy(async_download.full_urls[i], full_urls[i], sizeof(async_download.full_urls[i]));
		q_strlcpy(async_download.source_urls[i], source_urls[i], sizeof(async_download.source_urls[i]));
	}
	SDL_SetAtomicInt(&async_download.abort_requested, 0);
	SDL_UnlockMutex(async_download_mutex);

	async_download_last_progress_print = 0.0;
	CL_DownloadProgress_Begin(filename);

	thread = SDL_CreateThread(CL_AsyncDownload_Thread, "DownloadThread", NULL);
	if (!thread)
	{
		SDL_LockMutex(async_download_mutex);
		async_download.active = false;
		SDL_UnlockMutex(async_download_mutex);
		cls.download.active = false;
		if (!strcmp(cls.download.current, filename))
			cls.download.current[0] = '\0';
		async_download_last_progress_print = 0.0;
		Con_Printf("Unable to start download worker: %s\n", SDL_GetError());
		CL_SetWebDownloadResult(result_out, WEB_DOWNLOAD_RESULT_TRANSIENT);
		return false;
	}

	SDL_LockMutex(async_download_mutex);
	async_download.thread = thread;
	SDL_UnlockMutex(async_download_mutex);

	return true;
}

qboolean CL_AsyncDownload_StartSkybox(const char *filename, const char *url,
	web_download_result_t *result_out)
{
	const char *urls[1];

	urls[0] = url;
	return CL_AsyncDownload_Start(filename, urls, 1, true, NULL,
		false, false, result_out);
}

static void CL_ManualMapCompanions_Clear(void)
{
	memset(&manual_map_companions, 0, sizeof(manual_map_companions));
}

static void CL_ManualMapCompanions_StartNext(void)
{
	const char *urls[2];
	const char *filename;
	int i;

	while (manual_map_companions.active && manual_map_companions.next_file < 2)
	{
		filename = manual_map_companions.filenames[manual_map_companions.next_file++];
		if (COM_FileExists(filename, NULL))
			continue;

		for (i = 0; i < manual_map_companions.url_count; i++)
			urls[i] = manual_map_companions.urls[i];

		if (CL_AsyncDownload_Start(filename, urls, manual_map_companions.url_count,
			false, NULL, false, true, NULL))
			return;
	}

	CL_ManualMapCompanions_Clear();
}

static qboolean CL_AsyncDownload_RequestStop(void)
{
	qboolean active = false;
	qboolean done = false;

	if (!async_download_mutex)
		return false;

	SDL_LockMutex(async_download_mutex);
	active = async_download.active;
	done = async_download.done;
	if (active && !done)
		SDL_SetAtomicInt(&async_download.abort_requested, 1);
	SDL_UnlockMutex(async_download_mutex);

	if (!active)
		return false;

	if (!done)
		Con_Printf("Stopping download...\n");

	return true;
}

void CL_AsyncDownload_Frame(void)
{
	qboolean active, done, success, aborted, is_auto, is_optional, is_skybox;
	char filename[MAX_OSPATH];
	char tmp_path[MAX_OSPATH];
	char error[128];
	char source_url[MAX_URLPATH];
	char display_name[64];
	double received, total;
	long file_size;
	web_download_result_t download_result;
	SDL_Thread *thread = NULL;
	int current_url;

	if (!async_download_mutex)
		return;

	SDL_LockMutex(async_download_mutex);
	active = async_download.active;
	done = async_download.done;
	success = async_download.success;
	aborted = async_download.aborted;
	is_auto = async_download.is_auto;
	is_optional = async_download.is_optional;
	is_skybox = async_download.is_skybox;
	received = async_download.received;
	total = async_download.total;
	file_size = async_download.file_size;
	download_result = async_download.result;
	current_url = async_download.current_url;
	q_strlcpy(filename, async_download.filename, sizeof(filename));
	q_strlcpy(tmp_path, async_download.tmp_path, sizeof(tmp_path));
	q_strlcpy(error, async_download.error, sizeof(error));
	q_strlcpy(display_name, async_download.display_name, sizeof(display_name));
	if (current_url >= 0 && current_url < async_download.url_count)
		q_strlcpy(source_url, async_download.source_urls[current_url], sizeof(source_url));
	else
		source_url[0] = '\0';

	if (done)
	{
		thread = async_download.thread;
		async_download.thread = NULL;
	}
	SDL_UnlockMutex(async_download_mutex);

	if (!active)
		return;

	if (!done)
	{
		CL_DownloadProgress_Update(received, total);
		CL_AsyncDownload_PrintProgress(filename, source_url, display_name, received, total);
		return;
	}

	if (thread)
		SDL_WaitThread(thread, NULL);

	if (success)
	{
		qboolean finalized = CL_FinalizeDownloadFile(filename, tmp_path);
		char sizeStr[32];
		char tagbuf[64];
		const char *src;

		if (!finalized)
		{
			unlink(tmp_path);
			if (!is_auto || !CL_DownloadNameIsLoc(filename))
				Con_Printf("Download failed: %s\n", filename);
			success = false;
			download_result = WEB_DOWNLOAD_RESULT_TRANSIENT;
		}
		else
		{
			CL_DownloadProgress_Update((double)file_size, (double)file_size);
			CL_AsyncDownload_FormatSize(file_size, sizeStr, sizeof(sizeStr));
			src = display_name[0] ? display_name : DL_DisplayTag(source_url, tagbuf, sizeof(tagbuf));
			Con_Printf("Downloaded ^m%s^m (%s) from %s\n",
				COM_SkipPath(filename), sizeStr, src);
		}
	}
	else
	{
		unlink(tmp_path);
		if (aborted)
			Con_Printf("Download cancelled: %s\n", COM_SkipPath(filename));
		// auto-downloads probe optional files; a 404 just means the mirror
		// doesn't have it, which is expected and shouldn't spam the console
		else if (is_skybox)
			Con_DPrintf("Skybox face download failed: %s (%s)\n", filename,
				error[0] ? error : "not found");
		else if ((is_auto && (download_result == WEB_DOWNLOAD_RESULT_NOT_FOUND || CL_DownloadNameIsLoc(filename))) ||
			(is_optional && download_result == WEB_DOWNLOAD_RESULT_NOT_FOUND))
			Con_DPrintf("Download failed: %s (%s)\n", filename, error[0] ? error : "not found");
		else
		{
			if (error[0])
				Con_Printf("Download failed: %s (%s)\n", filename, error);
			else
				Con_Printf("Download failed: %s\n", filename);
		}
	}

	if (is_auto && !success)
	{
		if (!aborted && CL_DownloadNameIsLoc(filename))
			CL_OptionalDownloadCache_NoteWebFailure(filename, download_result);
		q_strlcpy(async_download_auto_failed, filename, sizeof(async_download_auto_failed));
		if (!strcmp(filename, "paks/ctf.pak"))
			downloadedctf = false; // let CL_CheckDownload rewrite star.mdl again so the protocol fallback requests the pak
	}

	SDL_LockMutex(async_download_mutex);
	async_download.active = false;
	async_download.done = false;
	async_download.success = false;
	async_download.aborted = false;
	async_download.received = 0.0;
	async_download.total = 0.0;
	async_download.file_size = 0;
	async_download.result = WEB_DOWNLOAD_RESULT_NONE;
	async_download.error[0] = '\0';
	SDL_UnlockMutex(async_download_mutex);

	cls.download.active = false;
	cls.download.chunked = false;
	cls.download.current[0] = '\0';
	cls.download.percent = success ? 100.0f : -1.0f;
	async_download_last_progress_print = 0.0;

	if (is_skybox)
		Sky_AsyncDownload_Complete(filename, source_url, success, aborted,
			download_result);

	if (manual_map_companions.active)
	{
		if (aborted || (!is_optional && !success))
			CL_ManualMapCompanions_Clear();
		else
			CL_ManualMapCompanions_StartNext();
	}
}

static void CL_AsyncDownload_Stop(qboolean destroy_mutex)
{
	SDL_Thread *thread = NULL;
	char tmp_path[MAX_OSPATH] = "";
	qboolean active = false;

	if (!async_download_mutex)
		return;

	SDL_LockMutex(async_download_mutex);
	active = async_download.active;
	if (active)
	{
		SDL_SetAtomicInt(&async_download.abort_requested, 1);
		thread = async_download.thread;
		async_download.thread = NULL;
		q_strlcpy(tmp_path, async_download.tmp_path, sizeof(tmp_path));
	}
	SDL_UnlockMutex(async_download_mutex);

	if (thread)
		SDL_WaitThread(thread, NULL);

	if (active && tmp_path[0])
		unlink(tmp_path);

	memset(&async_download, 0, sizeof(async_download));
	CL_ManualMapCompanions_Clear();
	async_download_last_progress_print = 0.0;
	async_download_auto_failed[0] = '\0';

	if (active)
	{
		if (cls.download.file)
		{
			fclose(cls.download.file);
			cls.download.file = NULL;
		}
		DL_FreeBlocks();
		cls.download.active = false;
		cls.download.chunked = false;
		cls.download.current[0] = '\0';
		cls.download.percent = -1.0f;
		cls.download.received = 0.0;
		cls.download.total = 0.0;
	}

	if (destroy_mutex)
	{
		SDL_DestroyMutex(async_download_mutex);
		async_download_mutex = NULL;
	}
}

void CL_AsyncDownload_Cancel(void)
{
	CL_AsyncDownload_Stop(false);
	Sky_AsyncDownload_Cancel();
}

void CL_LocDownload_Cancel(void)
{
	/* Automatic loc transfers are map-scoped now that they can outlive signon. */
	if (!cls.download.active || !CL_DownloadNameIsLoc(cls.download.current))
		return;

	if (CL_AsyncDownload_IsActive())
	{
		CL_AsyncDownload_Stop(false);
	}
	else if (cls.download.chunked)
	{
		DL_AbortChunked(true);
		cls.download.current[0] = '\0';
	}
	else
	{
		if (cls.download.file)
		{
			fclose(cls.download.file);
			cls.download.file = NULL;
			unlink(cls.download.temp);
		}
		DL_FreeBlocks();
		cls.download.active = false;
		cls.download.chunked = false;
		cls.download.current[0] = '\0';
		cls.download.size = 0;
		cls.download.completedbytes = 0;
		cls.download.percent = -1.0f;
		cls.download.received = 0.0;
		cls.download.total = 0.0;
	}

	CL_OptionalDownloadCache_ClearPending();
	async_download_auto_failed[0] = '\0';
}

void CL_AsyncDownload_Shutdown(void)
{
	CL_AsyncDownload_Stop(true);
	Sky_AsyncDownload_Cancel();
	CL_WebDownloadChecks_Shutdown();
}

//sent by the server to let us know that dp downloads can be used
void CL_ServerExtension_Download_f(void)
{
	if (Cmd_Argc() == 2)
		cl.protocol_dpdownload = atoi(Cmd_Argv(1));
}

//sent by the server to let us know when its finished sending the entire file
void CL_Download_Finished_f(void)
{
	if (CL_AsyncDownload_IsActive())
	{
		Con_DPrintf("Ignoring download finish during web download\n");
		return;
	}

	if (cls.download.chunked)
	{
		Con_DPrintf("Ignoring legacy download finish during chunked download\n");
		return;
	}

	if (cls.download.file)
	{
		unsigned int size;
		unsigned int hash;
		qboolean hashokay = false;

		if (Cmd_Argc() < 3)
		{
			Con_Warning("Download finished with insufficient arguments\n");
			goto cleanup;
		}

		if (!DL_ParseUnsigned(Cmd_Argv(1), &size) ||
			!DL_ParseUnsigned(Cmd_Argv(2), &hash))
		{
			Con_Warning("Download finished with invalid size/hash\n");
			goto cleanup;
		}

		if (!CL_DownloadNameIsValid(cls.download.current))
		{
			Con_Warning("Rejected downloaded filename \"%s\"\n", cls.download.current);
			goto cleanup;
		}

		if (size == cls.download.size)
		{
			byte buf[16384];
			unsigned int remaining = size;
			unsigned short crc;

			if (fseek(cls.download.file, 0, SEEK_SET) != 0)
			{
				Con_Warning("Download hash verify seek failure\n");
			}
			else
			{
				CRC_Init(&crc);
				while (remaining)
				{
					size_t chunk = remaining > sizeof(buf) ? sizeof(buf) : remaining;
					size_t bytes_read = fread(buf, 1, chunk, cls.download.file);
					size_t i;

					if (bytes_read != chunk)
						break;

					for (i = 0; i < bytes_read; i++)
						CRC_ProcessByte(&crc, buf[i]);

					remaining -= (unsigned int)bytes_read;
				}

				hashokay = (!remaining && hash == (unsigned int)crc);
				if (!hashokay)
					Con_Warning("Download hash failure\n");
			}
		}
		else
		{
			Con_Warning("Download size mismatch\n");
		}

cleanup:
		fclose(cls.download.file);
		cls.download.file = NULL;
		DL_FreeBlocks();
		if (hashokay)
		{
			if (CL_FinalizeDownloadFile(cls.download.current, cls.download.temp))
			{
				char sizeStr[32];
				CL_AsyncDownload_FormatSize((long)cls.download.size, sizeStr, sizeof(sizeStr));
				Con_SafePrintf("Downloaded %s (%s)\n", cls.download.current, sizeStr);
			}
			else
			{
				Con_Warning("Download of %s failed\n", cls.download.current);
				CL_OptionalDownloadCache_RecordCurrentServerTransient();
				unlink(cls.download.temp);
			}
		}
		else
		{
			Con_Warning("Download of %s failed\n", cls.download.current);
			CL_OptionalDownloadCache_RecordCurrentServerTransient();
			unlink(cls.download.temp);	//kill the temp
		}
	}

	cls.download.active = false;
	cls.download.chunked = false;
	cls.download.savename[0] = '\0';
}
qboolean CL_CancelActiveDownload(void)
{
	if (curl_download_active)
	{
		stop_curl_download = true;
		return true;
	}

	if (!cls.download.active && !CL_AsyncDownload_IsActive())
		return false;

	Cbuf_AddText("stopdownload\n");
	return true;
}

//sent by the server (or issued by the user) to stop the current download for any reason.
void CL_StopDownload_f(void)
{
	if (CL_AsyncDownload_RequestStop())
		return;

	if (cmd_source == src_server && cls.download.active && !cls.download.file &&
		CL_DownloadNameIsLoc(cls.download.current))
	{
		CL_OptionalDownloadCache_RecordServerMissing(cls.download.current);
	}

	if (!curl_download_active)
	{
		if (cls.download.chunked)
		{
			DL_AbortChunked(cmd_source != src_server);
			return;
		}
		if (cls.download.file)
		{
			fclose(cls.download.file);
			cls.download.file = NULL;
			unlink(cls.download.temp);
			DL_FreeBlocks();
		}
		cls.download.active = false;
		cls.download.chunked = false;
		cls.download.savename[0] = '\0';
	}
	else
		stop_curl_download = true;
}
//sent by the server to let us know that its going to start spamming us now.
void CL_Download_Begin_f(void)
{
	if (!cls.download.active)
		return;

	if (CL_AsyncDownload_IsActive())
	{
		Con_DPrintf("Ignoring download begin during web download\n");
		return;
	}

	if (cls.download.file)
		CL_StopDownload_f();

	//cl_downloadbegin size "name"
	DL_FreeBlocks();
	cls.download.chunked = false;
	cls.download.completedbytes = 0;
	cls.download.chunkedstaleuntil = 0;
	if (Cmd_Argc() < 2 || !DL_ParseUnsigned(Cmd_Argv(1), &cls.download.size))
	{
		Con_Warning("Download begin with invalid size\n");
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		cls.download.active = false;
		cls.download.size = 0;
		cls.download.percent = -1.0f;
		return;
	}
	if (!CL_DownloadSizeOkay(cls.download.size))
	{	// sv_startdownload is never sent, so the server sends nothing
		cls.download.active = false;
		cls.download.size = 0;
		cls.download.percent = -1.0f;
		cls.download.savename[0] = '\0';
		return;
	}
	CL_DownloadProgress_Update(0.0, (double)cls.download.size);

	COM_CreatePath(cls.download.temp);
	cls.download.file = fopen(cls.download.temp, "wb+");	//+ so we can read the data back to validate it
	if (!cls.download.file)
	{
		Con_Warning("Unable to open download temp file for %s\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		cls.download.active = false;
		cls.download.size = 0;
		cls.download.percent = -1.0f;
		return;
	}

	if ((double)cls.download.size > 5 * 1024 * 1024) // woods anything over 5mb suggest alternative download
	Con_Printf("\nwarning: large file size items usually have additional assets, recommended download outside of QSSM\n\n");

	if (!DL_SendDownloadCommand("sv_startdownload\n"))
	{
		Con_Warning("Unable to request download start; command buffer is full\n");
		CL_StopDownload_f();
	}
}

void CL_Download_Data(void)
{
	byte *data;
	unsigned int start, size;
	start = MSG_ReadLong();
	size = (unsigned short)MSG_ReadShort();
	data = MSG_ReadData(size);
	if (msg_badread)
		return;
	if (cls.download.chunked)
		return;
	if (!cls.download.file)
		return;	//demo started mid-record? something weird anyway
	if (start > cls.download.size || size > cls.download.size - start)
	{
		Con_Warning("Download of %s received out-of-range data\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		CL_StopDownload_f();
		return;
	}

	if (fseek(cls.download.file, start, SEEK_SET) != 0 ||
		fwrite(data, 1, size, cls.download.file) != size)
	{
		Con_Warning("Download of %s failed while writing data\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		CL_StopDownload_f();
		return;
	}
	CL_DownloadProgress_Update((double)(start + size), (double)cls.download.size);

	if (!CL_DownloadNameIsLoc(cls.download.current))
		Con_SafePrintf("Downloading %s (%.2f MB): ^m%d%%\r", cls.download.current, (double)cls.download.size / (1024 * 1024), (int)(100 * (start + size) / (double)cls.download.size)); // woods add file size info

	//should maybe use unreliables, but whatever, shouldn't matter too much, it'll still complete
	(void)DL_SendLegacyDownloadAck(start, size);
}

void CL_Download_Chunked(void)
{
	int chunknum = MSG_ReadLong();
	byte *data;
	unsigned int chunk, maxchunk, offset, wanted, credited;
	qboolean rate_updated = false;

	if (chunknum == -1)
	{
		int size = MSG_ReadLong();
		const char *name;

		if ((unsigned int)size == 0x80000000u)
		{
			unsigned int low = MSG_ReadLong();
			unsigned int high = MSG_ReadLong();

			name = MSG_ReadString();
			if (msg_badread || high != 0 || low > 0x7fffffffu)
			{
				Con_Warning("Server offered an unsupported large download\n");
				CL_OptionalDownloadCache_RecordCurrentServerTransient();
				DL_AbortChunked(true);
				return;
			}
			size = (int)low;
		}
		else
			name = MSG_ReadString();
		if (msg_badread)
			return;

		if (size < 0)
		{
			const char *refused_name = name && name[0] ? name : cls.download.current;
			if (CL_DownloadNameIsLoc(refused_name))
			{
				if (size == DLERR_UNKNOWN)
					CL_OptionalDownloadCache_RecordServerTransient(refused_name);
				else
					CL_OptionalDownloadCache_RecordServerMissing(refused_name);
			}
			if (!CL_DownloadNameIsLoc(refused_name))
				Con_Warning("Server refused download of %s\n", refused_name);
			DL_AbortChunked(false);
			return;
		}

		if (!cls.download.active)
		{
			Con_DPrintf("Ignoring unexpected chunked download start for %s\n", name);
			return;
		}
		if (CL_AsyncDownload_IsActive())
		{
			Con_DPrintf("Ignoring chunked download start during web download\n");
			return;
		}
		if (name && name[0] && strcmp(name, cls.download.current))
		{
			Con_Warning("Server sent the wrong download (%s instead of %s)\n", name, cls.download.current);
			CL_OptionalDownloadCache_RecordCurrentServerTransient();
			DL_AbortChunked(true);
			return;
		}
		if (!CL_DownloadSizeOkay((unsigned int)size))
		{
			DL_AbortChunked(true);
			return;
		}
		if (cls.download.file)
		{	// a repeated start restarts the same file: keep its csprogs destination
			char savename[sizeof(cls.download.savename)];
			q_strlcpy(savename, cls.download.savename, sizeof(savename));
			DL_ClearChunkedState(true);
			q_strlcpy(cls.download.savename, savename, sizeof(cls.download.savename));
		}
		else
			DL_FreeBlocks();
		cls.download.active = true;
		cls.download.chunked = true;
		cls.download.size = (unsigned int)size;
		cls.download.completedbytes = 0;
		cls.download.ratebytes = 0;
		cls.download.rate = 0;
		cls.download.ratetime = realtime;
		DL_InitChunkedPacing();
		CL_DownloadProgress_Update(0.0, (double)cls.download.size);

		COM_CreatePath(cls.download.temp);
		cls.download.file = fopen(cls.download.temp, "wb+");
		if (!cls.download.file)
		{
			Con_Warning("Unable to open download temp file for %s\n", cls.download.current);
			CL_OptionalDownloadCache_RecordCurrentServerTransient();
			DL_AbortChunked(true);
			return;
		}

		if ((double)cls.download.size > 5 * 1024 * 1024)
			Con_Printf("\nwarning: large file size items usually have additional assets, recommended download outside of QSSM\n\n");

		if (cls.download.size)
		{
			cls.download.dlblocks = DL_NewBlock(0, cls.download.size, DLB_MISSING);
		}
		else
			DL_FinishChunked();
		return;
	}

	data = MSG_ReadData(DLBLOCKSIZE);
	if (msg_badread)
		return;
	if (chunknum < 0 || !cls.download.active || !cls.download.chunked || !cls.download.file)
		return;
	if (cls.download.chunksequence_valid && cls.netcon && !cls.demoplayback &&
		(int)((unsigned int)NET_QSocketGetSequenceIn(cls.netcon) - cls.download.chunksequence) < 0)
		return;	//an old download's reply arrived after the new reliable start.
	if (!cls.download.size)
		return;

	chunk = (unsigned int)chunknum;
	maxchunk = (cls.download.size - 1) / DLBLOCKSIZE;
	if (chunk > maxchunk)
		return;
	if (!DL_ChunkExpected(chunk))
		return;	//duplicates need neither another write nor another RTT sample.
	offset = chunk * DLBLOCKSIZE;
	wanted = cls.download.size - offset;
	if (wanted > DLBLOCKSIZE)
		wanted = DLBLOCKSIZE;

	/* This wb+ stream only writes during chunk reception. A read here would
	 * require a positioning operation before the next write, even at offset. */
	if ((ftell(cls.download.file) != (long long)offset &&
		fseek(cls.download.file, offset, SEEK_SET) != 0) ||
		fwrite(data, 1, wanted, cls.download.file) != wanted)
	{
		Con_Warning("Download of %s failed while writing chunk\n", cls.download.current);
		CL_OptionalDownloadCache_RecordCurrentServerTransient();
		DL_AbortChunked(true);
		return;
	}

	DL_RecordChunkRTT(offset);
	credited = DL_MarkBlockReceived(offset, offset + wanted);
	if (credited)
	{
		cls.download.chunkprogress_time = realtime;
		if (!cls.download.chunkreliable)
			cls.download.chunkunreliable_ok = true;
		cls.download.completedbytes += credited;
		if (cls.download.completedbytes > cls.download.size)
			cls.download.completedbytes = cls.download.size;
		rate_updated = CL_DownloadProgress_Update(
			(double)cls.download.completedbytes, (double)cls.download.size);
	}

	if (rate_updated && !CL_DownloadNameIsLoc(cls.download.current))
	{
		Con_SafePrintf("Downloading %s ^m%d%%^m - ^g%d^g KB/s\r",
			cls.download.current, (int)cls.download.percent, cls.download.rate / 1024);
	}

	if (!cls.download.dlblocks)
		DL_FinishChunked();
}

//returns true if we should block waiting for a download, false if there's no point.
qboolean CL_CheckDownload(const char *filename)
{
	if (sv.active)
		return false;	//no point downloading if we're the server...
	if (*filename == '*')
		return false;	//don't download these...
	if (cls.download.active || curl_download_active)
		return true;	//block while we're already downloading something
	if (cl.wronggamedir && allow_download.value != 3) // woods, allow_download 3 forces downloads even on a gamedir mismatch
		return false;	//don't download them into the wrong place. this may be awkward for id1 content though (if such a thing logically exists... like custom maps).
	if (*cls.download.current && !strcmp(cls.download.current, filename))
		return false;	//if the previous download failed, don't endlessly retry.
	if (COM_FileExists(filename, NULL))
		return false;	//no need to download anything.
	if (cls.demoplayback)
		return false;

	// woods, lets try curl web download first #webdl (much faster) #webdl

	char local_path[MAX_OSPATH]; // Define the max path length	
	char modified_filename[MAX_OSPATH];
	qboolean is_loc;

	if (!strcmp(filename, "progs/star.mdl") && downloadedctf == false) // since we don't download files inside a pak, lets download the pak for ctf
	{
		q_strlcpy(modified_filename, "paks/ctf.pak", sizeof(modified_filename));
		filename = modified_filename;
		Con_Printf("\nfull ctf installation not detected, downloading ctf pak...\n\n");
		downloadedctf = true;
	}

	if (COM_IsPackageExtension(COM_FileGetExtension(filename)))
	{
		if (!COM_DownloadPackageNameOkay(filename))
			return false;
	}
	else if (!COM_DownloadNameOkay(filename))
	{
		return false;
	}

	if (*cls.download.current && !strcmp(cls.download.current, filename))
		return false;
	if (COM_FileExists(filename, NULL))
		return false;
	/* Report a copy like a finished download: one more poll, so the signon
	 * stages ahead of this one (the skybox prefetch waits on the BSP) see the
	 * new file.  The next call finds it via COM_FileExists. #siblingcopy */
	if (CL_CopyFromOtherGameDir(filename) && COM_FileExists(filename, NULL))
		return true;

	is_loc = CL_DownloadNameIsLoc(filename);
	if (is_loc && CL_OptionalDownloadCache_ShouldSkip(filename))
		return false;

	if ((size_t)q_snprintf(local_path, sizeof(local_path), "%s/%s", com_gamedir, filename) >= sizeof(local_path))
		return false;

	if (strcmp(async_download_auto_failed, filename) != 0) // skip the mirrors if they already failed for this file
	{
		const char *urls[2];
		int url_count = 0;
		qboolean mirror_unchecked = false;
		web_download_result_t start_result = WEB_DOWNLOAD_RESULT_NONE;

		if (cl_web_download_url.string != NULL && cl_web_download_url.string[0] != '\0')
		{
			if (webcheck) // only run if server is verified
				urls[url_count++] = cl_web_download_url.string;
			else
				mirror_unchecked = true;
		}
		if (cl_web_download_url2.string != NULL && cl_web_download_url2.string[0] != '\0')
		{
			if (web2check) // only run if server is verified
				urls[url_count++] = cl_web_download_url2.string;
			else
				mirror_unchecked = true;
		}

		if (is_loc)
			CL_OptionalDownloadCache_BeginAttempt(filename, mirror_unchecked);

		if (url_count > 0)
		{
			if (CL_AsyncDownload_Start(filename, urls, url_count, false, NULL, true, false, &start_result))
				return true; // block; on failure CL_AsyncDownload_Frame records it and we fall through to the server download next poll

			if (start_result != WEB_DOWNLOAD_RESULT_NONE)
			{
				q_strlcpy(async_download_auto_failed, filename, sizeof(async_download_auto_failed));
				if (is_loc)
					CL_OptionalDownloadCache_NoteWebFailure(filename, start_result);
			}
		}
	}

	// woods, if not available via web, try the server #webdl

	if (!CL_ServerDownloadAvailable())
	{
		if (is_loc)
			CL_OptionalDownloadCache_RecordNoServerFallback(filename);
		return false;	//can't download anyway
	}

	CL_DownloadProgress_Begin(filename);
	cls.download.chunked = !!(cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS);
	q_snprintf (cls.download.temp, sizeof(cls.download.temp), "%s/%s.tmp", com_gamedir, filename);
	if (!strstr(filename, ".loc")) // woods, don't show attempt
		Con_Printf("Downloading %s...\r", filename);
	if (!DL_SendDownloadCommand(va("download \"%s\"\n", filename)))
	{
		Con_DPrintf("Download request for %s delayed; command buffer is full\n", filename);
		cls.download.active = false;
		cls.download.chunked = false;
		cls.download.current[0] = '\0';
		cls.download.percent = -1.0f;
	}
	return true;
}

/* True when the file the CSQC loader would find under this name has the
 * advertised hash and size. A truncated or corrupt cache entry fails this, so
 * it is downloaded again (finalize replaces it) instead of blocking CSQC. */
static qboolean CL_CSProgsFileMatches(const char *name, unsigned int hash, unsigned int size)
{
	byte *data = COM_LoadMallocFile(name, NULL);
	qboolean match;

	if (!data)
		return false;
	match = Com_BlockChecksum(data, com_filesize) == hash &&
		(!size || (unsigned int)com_filesize == size);
	free(data);
	return match;
}

/*
==================
CL_CheckCSProgsDownload

Like FTE's cl_download_csprogs: fetch the server's csprogs.dat before
CL_LoadCSProgs runs, so full CSQC works without a manual install.  It always
comes from the game server itself (never the web mirrors, which cannot know
which build this server runs) and is saved as csprogsvers/<hash>.dat.
Returns true while the signon should wait for it.
==================
*/
static unsigned int cl_csprogs_attempted_hash;
static qboolean cl_csprogs_attempted;		// per connection: a refusal here must not block the next server
static qboolean cl_csprogs_failure_reported;
static qboolean cl_csprogs_badkey_reported;
static double cl_csprogs_progress_time;
static double cl_csprogs_progress_bytes;

void CL_ResetCSProgsDownload(void)
{
	cl_csprogs_attempted = false;
	cl_csprogs_failure_reported = false;
	cl_csprogs_badkey_reported = false;
}

/* Records the download stage's outcome for cl_status; always "don't wait". */
static qboolean CL_CSProgsDownloadStatus(const char *text)
{
	q_strlcpy(cl_csqcstatus.download, text, sizeof(cl_csqcstatus.download));
	return false;
}

static qboolean CL_CheckCSProgsDownload(void)
{
	extern cvar_t cl_nocsqc, cl_download_csprogs;
	char hashbuf[64], sizebuf[64], versioned[MAX_QPATH];
	const char *val;
	unsigned int hash, size;

	if (!pr_checkextension.value || cl_nocsqc.value)
		return CL_CSProgsDownloadStatus("not needed (csqc disabled)");
	if (sv.active || cls.demoplayback)	// a local server's csprogs.dat is already on disk; demos can't download
		return CL_CSProgsDownloadStatus(sv.active ? "not needed (local server)" : "not needed (demo)");
	if (cls.download.active && CL_DownloadIsCSProgs(cls.download.current))
	{	/* Optional content: a server that never answers must not hold the
		 * signon forever. Abort after a stretch with no bytes arriving. */
		double got = cls.download.received;
		if (got != cl_csprogs_progress_bytes)
		{
			cl_csprogs_progress_bytes = got;
			cl_csprogs_progress_time = realtime;
		}
		else if (realtime - cl_csprogs_progress_time > 20.0)
		{
			Con_Warning("%s download stalled\n", CL_CSPROGS_DOWNLOAD_NAME);
			CL_CancelActiveDownload();	// queued; don't warn again before it runs
			cl_csprogs_progress_time = realtime;
		}
		return true;
	}
	if (cls.download.active || curl_download_active)
		return true;

	val = Info_GetKey(cl.serverinfo, "*csprogs", hashbuf, sizeof(hashbuf));
	if (!*val)
		return CL_CSProgsDownloadStatus("server has no csqc");
	{	// both keys must be whole numbers (an absent size is allowed)
		const char *sizeval = Info_GetKey(cl.serverinfo, "*csprogssize", sizebuf, sizeof(sizebuf));
		char *hashend, *sizeend;
		unsigned long h = strtoul(val, &hashend, 0);
		unsigned long sz = strtoul(sizeval, &sizeend, 0);
		if (hashend == val || *hashend || h > 0xffffffffUL ||
			(*sizeval && (*sizeend || sz > 0xffffffffUL)))
		{
			if (!cl_csprogs_badkey_reported)
			{
				Con_Warning("corrupt *csprogs key in serverinfo\n");
				cl_csprogs_badkey_reported = true;
			}
			return CL_CSProgsDownloadStatus("skipped (corrupt *csprogs key)");
		}
		hash = (unsigned int)h;
		size = (unsigned int)sz;
	}
	if ((size_t)q_snprintf(versioned, sizeof(versioned), "csprogsvers/%x.dat", hash) >= sizeof(versioned))
		return false;

	if (CL_CSProgsFileMatches(versioned, hash, size))
		return CL_CSProgsDownloadStatus(cl_csprogs_attempted && cl_csprogs_attempted_hash == hash ?
			va("downloaded (%s)", versioned) : va("cached (%s)", versioned));
	if (CL_CSProgsFileMatches(CL_CSPROGS_DOWNLOAD_NAME, hash, size))
		return CL_CSProgsDownloadStatus("not needed (local csprogs.dat matches)");
	if (!cl_download_csprogs.value)
		return CL_CSProgsDownloadStatus("skipped (cl_download_csprogs 0)");
	if (cl_csprogs_attempted && cl_csprogs_attempted_hash == hash)
	{	// tried this build on this connection and still have no good copy
		if (!cl_csprogs_failure_reported)
		{
			Con_Printf("CSQC download failed. Continuing without server CSQC.\n");
			cl_csprogs_failure_reported = true;
		}
		return CL_CSProgsDownloadStatus("failed");
	}
	if (cl.wronggamedir && allow_download.value != 3)	// same rule as every other download
		return CL_CSProgsDownloadStatus("skipped (gamedir differs from the server's)");
	if (size > CL_CSPROGS_MAX_SIZE)
	{
		Con_Printf("Not downloading %s: too large\n", CL_CSPROGS_DOWNLOAD_NAME);
		return CL_CSProgsDownloadStatus("skipped (too large)");
	}
	if (!allow_download.value)
		return CL_CSProgsDownloadStatus("skipped (allow_download 0)");
	if (!CL_ServerDownloadAvailable())
	{
		Con_DPrintf("Not downloading %s: server downloads unavailable\n", CL_CSPROGS_DOWNLOAD_NAME);
		return CL_CSProgsDownloadStatus("skipped (server downloads unavailable)");
	}

	cl_csprogs_attempted = true;
	cl_csprogs_attempted_hash = hash;
	cl_csprogs_failure_reported = false;
	cl_csprogs_progress_time = realtime;
	cl_csprogs_progress_bytes = -1.0;
	cl_csprogs_expected_hash = hash;
	cl_csprogs_expected_size = size;

	CL_CSProgsDownloadStatus("in progress");
	CL_DownloadProgress_Begin(CL_CSPROGS_DOWNLOAD_NAME);
	q_strlcpy(cls.download.savename, versioned, sizeof(cls.download.savename));
	cls.download.chunked = !!(cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS);
	q_snprintf(cls.download.temp, sizeof(cls.download.temp), "%s/%s.tmp", com_gamedir, versioned);
	Con_Printf("Downloading %s...\r", CL_CSPROGS_DOWNLOAD_NAME);
	if (!DL_SendDownloadCommand(va("download \"%s\"\n", CL_CSPROGS_DOWNLOAD_NAME)))
	{
		Con_DPrintf("Download request for %s delayed; command buffer is full\n", CL_CSPROGS_DOWNLOAD_NAME);
		cls.download.active = false;
		cls.download.chunked = false;
		cls.download.current[0] = '\0';
		cls.download.savename[0] = '\0';
		cls.download.percent = -1.0f;
		cl_csprogs_attempted = false;	// nothing went out; retry next poll
	}
	return true;
}

extern qboolean Sky_IsSkyboxWorldspawnKey(const char *key); // gl_sky.c, keeps key recognition in sync

// Appends a worldspawn sky value to a space-separated accumulator. The value may
// itself be a multi-skybox list ("a b c"); the downloader re-tokenizes the whole
// buffer, so we just join raw values here.
static void Sky_AppendSkyName(char *outbuf, size_t outsz, const char *value)
{
	if (!value || !value[0])
		return;
	if (outbuf[0])
		q_strlcat(outbuf, " ", outsz);
	q_strlcat(outbuf, value, outsz);
}

/*
=============================================================================
 Sky_ScanWorldspawnSkyKeys -- woods
-----------------------------------------------------------------------------
Scans an entity string for worldspawn skybox keys (sky/skyname/qlsky/skybox
and the numbered variants, see Sky_IsSkyboxWorldspawnKey) and appends every
value found to *outbuf. Only the first entity block is read, matching what
Sky_NewMap treats as worldspawn.
=============================================================================
*/
static qboolean Sky_ScanWorldspawnSkyKeys (const char *data, char *outbuf, size_t outsz)
{
	qboolean ok = false;

	/* COM_Parse skips comments; require worldspawn first, as Sky_NewMap does. */
	data = COM_Parse(data);
	if (!data || com_token[0] != '{')
		return false;

	while ((data = COM_Parse(data)) != NULL)
	{
		char key[128];

		if (com_token[0] == '}')
			break;

		if (com_token[0] == '_')
			q_strlcpy(key, com_token + 1, sizeof(key));
		else
			q_strlcpy(key, com_token, sizeof(key));
		while (key[0] && key[strlen(key)-1] == ' ') /* as Sky_NewMap does */
			key[strlen(key)-1] = 0;

		data = COM_ParseEx(data, CPE_ALLOWTRUNC);
		if (!data)
			break;

		if (Sky_IsSkyboxWorldspawnKey(key))
		{
			Sky_AppendSkyName(outbuf, outsz, com_token);
			ok = true;
		}
	}

	return ok;
}

/*
=============================================================================
 Sky_PeekSkyKeyFromBSP -- woods
-----------------------------------------------------------------------------
Looks for worldspawn skybox keys in a map, ahead of loading it, so the faces
can be prefetched before signon.

Follows the same precedence as Mod_LoadEntities: an external .ent file
*replaces* the embedded entity lump, so when one applies its worldspawn is the
only thing consulted -- even if it names no sky at all. Reading the lump first
made the prefetcher download (and then warn about) a sky the .ent had
overridden.

Returns true and puts a space-separated list of every sky name found in *outbuf
(truncated to outsz-1); otherwise returns false and leaves *outbuf empty.
=============================================================================
*/
qboolean Sky_PeekSkyKeyFromBSP(const char* bspname,
	char* outbuf,
	size_t      outsz)
{
	dheader_t  hdr;
	lump_t* ent;
	fshandle_t f;
	char* lump = NULL;
	char entfilename[MAX_QPATH];
	int filesize;
	unsigned int bsp_path_id = 0, ent_path_id = 0;
	unsigned int crc = 0;
	qboolean   ok = false;

	/* ------------------ sanity ------------------ */
	if (!outsz)
		return false;
	*outbuf = 0;

	/* Local server already loaded the world BSP and resolved any external .ent. */
	if (sv.active && sv.qcvm.worldmodel && !strcmp(sv.qcvm.worldmodel->name, bspname) && sv.qcvm.worldmodel->entities)
		return Sky_ScanWorldspawnSkyKeys(sv.qcvm.worldmodel->entities, outbuf, outsz);

	/* ------------------ open BSP ---------------- */
	filesize = COM_FOpenFile(bspname, &f, &bsp_path_id);
	if (filesize < (int)sizeof(hdr) || !FS_IsOpen(&f))
		goto done;

	/* read + validate header */
	if (FS_fread(&hdr, sizeof(hdr), 1, &f) != 1)
		goto done;

	hdr.version = LittleLong(hdr.version);
	if (hdr.version != BSPVERSION &&
		hdr.version != BSP2VERSION_2PSB &&
		hdr.version != BSP2VERSION_BSP2 &&
		hdr.version != BSPVERSION_QUAKE64)
		goto done;

	/* ---- read the entity lump (needed for the "@crc" .ent variants) ---- */
	ent = &hdr.lumps[LUMP_ENTITIES];
	ent->fileofs = LittleLong(ent->fileofs);
	ent->filelen = LittleLong(ent->filelen);
	if ((size_t)ent->fileofs > (size_t)filesize ||
		(size_t)ent->filelen > (size_t)filesize - (size_t)ent->fileofs)
		goto done;

	if (ent->filelen > 0)
	{
		if (FS_fseek(&f, ent->fileofs, SEEK_SET) != 0)
			goto done;

		/* Large maps can exceed the entire zone. Use the heap and read the
		 * full validated lump so CRC-specific overrides match Mod_LoadEntities. */
		lump = (char*)malloc((size_t)ent->filelen + 1);
		if (!lump || FS_fread(lump, 1, ent->filelen, &f) != (size_t)ent->filelen)
			goto done; /* an unreadable lump must not turn into a CRC of zero */

		lump[ent->filelen] = 0;
		crc = CRC_Block((const byte*)lump, ent->filelen - 1);
	}
	FS_fclose(&f);

	/* ---------------- external .ent wins -------------- */
	if (Mod_FindExternalEntFile(bspname, crc, entfilename, sizeof(entfilename), &ent_path_id) &&
		ent_path_id >= bsp_path_id) /* same rule Mod_LoadEntities applies */
	{
		char* ebuf = (char*)COM_LoadMallocFile(entfilename, NULL);
		if (ebuf)
		{
			ok = Sky_ScanWorldspawnSkyKeys(ebuf, outbuf, outsz);
			free(ebuf);
			goto done; /* the .ent replaced the lump, sky key or not */
		}
	}

	/* --------------- embedded lump ---------- */
	if (lump)
		ok = Sky_ScanWorldspawnSkyKeys(lump, outbuf, outsz);

done:
	if (FS_IsOpen(&f))
		FS_fclose(&f);
	free(lump);
	return ok;
}

extern qboolean Sky_DownloadsDisabled(void);
extern int Sky_AddMapSkyboxChoices(char choices[][MAX_QPATH], int count, int maxchoices, const char *value); // gl_sky.c, shared parse/dedupe

//download+load models and sounds as needed, once complete let the server know we're ready for the next stage.
//returning false will trigger nops.
static qboolean CL_CheckDownloads_Load(void)
{
	int i;
	cl.suppress_precache_miss_warnings = false;
	if (!cl.csprogs_download)
	{	// first, like FTE: CL_LoadCSProgs runs as soon as every stage passes
		if (CL_CheckCSProgsDownload())
			return false;
		cl.csprogs_download = 1;
	}
	if (cl.model_download == 0 && cl.model_count && cl.model_name[1][0]) // woods
	{	//haxors, download the lit first, but only if we don't already have the bsp
		//this ensures that we don't keep requesting the lit for maps that just don't have one (although may be problematic if the first server we find deleted them all, but oh well)
		char litname[MAX_QPATH];
		char *ext;
		q_strlcpy(litname, cl.model_name[1], sizeof(litname));
		ext = (char*)COM_FileGetExtension(litname);
		if (!q_strcasecmp(ext, "bsp"))
		{
			if (!COM_FileExists(litname, NULL))
			{
				strcpy(ext, "lit");
				if (CL_CheckDownload(litname))
					return false;
			}
		}
		cl.model_download++;
	}

	if (cl.skybox_download == 0                   /* run once              */
		&& cl.model_name[1][0]                    /* we know the BSP path  */
		&& COM_FileExists(cl.model_name[1], NULL)) /* BSP already here      */
	{
		if (Sky_AsyncDownload_IsActive())
			return false;

		if (!Sky_AsyncDownload_Finished() && !Sky_DownloadsDisabled())
		{
			char skylist[1024] = { 0 };

			if (Sky_PeekSkyKeyFromBSP(cl.model_name[1], skylist, sizeof(skylist))
				&& skylist[0])
			{
				/* The coordinator preserves the old face/mirror/extension order,
				 * but each individual transfer runs on the existing SDL worker. */
				char skychoices[16][MAX_QPATH];
				int skycount = Sky_AddMapSkyboxChoices(skychoices, 0,
					(int)countof(skychoices), skylist);

				if (Sky_AsyncDownload_Start(skychoices, skycount) &&
					Sky_AsyncDownload_IsActive())
					return false;
				Sky_AsyncDownload_Finished();
			}
		}

		cl.skybox_download++;      /* advance after the coordinator drains */
	}

	if (cl.model_download < cl.model_count || cl.sound_download < cl.sound_count)
	{
	extern double com_findfile_time, texmgr_load_time;
	extern unsigned int com_findfile_calls, texmgr_load_calls;
	qboolean profile = developer.value != 0;
	double ff0 = 0, tm0 = 0, t0 = 0, t_models = 0;
	unsigned int ffc0 = 0, tmc0 = 0;

	if (profile)
	{
		ff0 = com_findfile_time;
		tm0 = texmgr_load_time;
		t0 = Sys_DoubleTime ();
		ffc0 = com_findfile_calls;
		tmc0 = texmgr_load_calls;
	}

	for (; cl.model_download < cl.model_count; )
	{
		if (cl.model_name[cl.model_download][0]) // woods
		{
			if (CL_CheckDownload(cl.model_name[cl.model_download]))
				return false;
			cl.suppress_precache_miss_warnings = cl.wronggamedir;
			cl.model_precache[cl.model_download] = Mod_ForName (cl.model_name[cl.model_download], false);
			cl.suppress_precache_miss_warnings = false;
			if (cl.model_precache[cl.model_download] == NULL)
			{
				Host_Error ("Model %s not found", cl.model_name[cl.model_download]);
			}
		}
		cl.model_download++;
	}

	if (profile)
	{
		t_models = Sys_DoubleTime ();
		Con_DPrintf ("model precache: %.1fms (findfile %.1fms/%u texmgr %.1fms/%u)\n", (t_models-t0)*1000.0,
			(com_findfile_time-ff0)*1000.0, com_findfile_calls-ffc0, (texmgr_load_time-tm0)*1000.0, texmgr_load_calls-tmc0);
		ff0 = com_findfile_time;
		ffc0 = com_findfile_calls;
	}

	for (; cl.sound_download < cl.sound_count; )
	{
		if (*cl.sound_name[cl.sound_download])
		{
			if (CL_CheckDownload(va("sound/%s", cl.sound_name[cl.sound_download])))
				return false;
			cl.suppress_precache_miss_warnings = cl.wronggamedir;
			cl.sound_precache[cl.sound_download] = S_PrecacheSound (cl.sound_name[cl.sound_download]);
			cl.suppress_precache_miss_warnings = false;
		}
		cl.sound_download++;
	}

	if (profile)
		Con_DPrintf ("sound precache: %.1fms (findfile %.1fms/%u)\n", (Sys_DoubleTime()-t_models)*1000.0,
			(com_findfile_time-ff0)*1000.0, com_findfile_calls-ffc0);
	}

	CL_MaybePrintLateWrongGameDirWarning();

	if (!cl.worldmodel && cl.model_count >= 2)
	{
	// local state
		cl.entities[0].model = cl.worldmodel = cl.model_precache[1];
		cl.entities[0].netstate = nullentitystate;
		if (cl.worldmodel->type != mod_brush)
		{
			if (cl.worldmodel->type == mod_ext_invalid)
				Host_Error ("Worldmodel %s was not loaded", cl.model_name[1]);
			else
				Host_Error ("Worldmodel %s is not a brushmodel", cl.model_name[1]);
		}

		//fixme: deal with skybox somehow

		if (developer.value)
		{
			extern double com_findfile_time, texmgr_load_time;
			extern unsigned int com_findfile_calls, texmgr_load_calls;
			double ff0 = com_findfile_time, tm0 = texmgr_load_time;
			unsigned int ffc0 = com_findfile_calls, tmc0 = texmgr_load_calls;
			double t_newmap = Sys_DoubleTime ();
			R_NewMap ();
			Con_DPrintf ("R_NewMap: %.1fms (findfile %.1fms/%u texmgr %.1fms/%u)\n", (Sys_DoubleTime()-t_newmap)*1000.0,
				(com_findfile_time-ff0)*1000.0, com_findfile_calls-ffc0, (texmgr_load_time-tm0)*1000.0, texmgr_load_calls-tmc0);
		}
		else
			R_NewMap ();

#ifdef PSET_SCRIPT
		//the protocol changing depending upon files found on the client's computer is of course a really shit way to design things
		//especially when users have a nasty habit of changing config files.
		if (cl.protocol == PROTOCOL_VERSION_DP7)
		{
			PScript_FindParticleType("effectinfo.");	//make sure this is implicitly loaded.
			COM_Effectinfo_Enumerate(CL_GenerateRandomParticlePrecache);
			cl.protocol_particles = true;
		}
		else if (cl.protocol_pext2 || (cl.protocol_pext1&PEXT1_CSQC))
			cl.protocol_particles = true;	//doesn't have a pext flag of its own, but at least we know what it is.
#endif
	}

	//make sure ents have the correct models, now that they're actually loaded.
	for (i = 0; i < cl.num_statics; i++)
	{
		if (cl.static_entities[i].ent->model)
			continue;
		cl.static_entities[i].ent->model = cl.model_precache[cl.static_entities[i].ent->netstate.modelindex];
		InvalidateTraceLineCache();
		CL_LinkStaticEnt(&cl.static_entities[i]);
	}
	CL_SpawnClientLightCandles ();
	return true;
}

qboolean CL_CheckDownloads(void)
{
	qboolean done;

	COM_BeginLoadCache ();
	done = CL_CheckDownloads_Load ();
	COM_EndLoadCache ();
	return done;
}

void CL_LocDownload_Frame(void)
{
	char locname[MAX_QPATH];

	/* Locations are optional; fetch them only after required precaches and
	 * signon have completed, then CL_FinalizeDownloadFile hot-loads them. */
	if (cl.loc_download || cls.state != ca_connected || cls.signon != SIGNONS ||
		cls.demoplayback || !cl.worldmodel || !cl.mapname[0])
	{
		return;
	}

	if ((size_t)q_snprintf(locname, sizeof(locname),
		"locs/%s.loc", cl.mapname) >= sizeof(locname))
	{
		cl.loc_download++;
		return;
	}

	if (!COM_FileExists(locname, NULL) && CL_CheckDownload(locname))
		return;

	cl.loc_download++;
}

/*
====================
CL_ManualDownload_f -- woods #manualdownload
====================
*/
static qboolean CL_ManualDownloadNameHasPrefix(const char *filename, const char *prefix)
{
    return !q_strncasecmp(filename, prefix, strlen(prefix));
}

static void CL_ManualDownloadSetPrefixedName(const char *filename, const char *prefix, char *out, size_t outsize)
{
    if (CL_ManualDownloadNameHasPrefix(filename, prefix))
        q_snprintf(out, outsize, "%s%s", prefix, filename + strlen(prefix));
    else
        q_snprintf(out, outsize, "%s%s", prefix, filename);
}

static qboolean CL_ManualDownloadNormalizeName(const char *filename, char *out, size_t outsize)
{
    const char* extension;

    if (!filename || !filename[0])
        return false;

    if (!q_strcasecmp(filename, "ctf"))
	{
        q_strlcpy(out, "paks/ctf.pak", outsize);
        return true;
	}
    else if (!q_strcasecmp(filename, "ra"))
	{
        q_strlcpy(out, "paks/ra.pak", outsize);
        return true;
	}

    extension = COM_FileGetExtension(filename);
    if (!extension[0])
	{
		Con_Printf("Please use a filename with an extension (bsp, lit, loc, mdl, or wav)\n");
        return false;
	}

    if (!q_strcasecmp(extension, "bsp") || !q_strcasecmp(extension, "lit"))
	{
        CL_ManualDownloadSetPrefixedName(filename, "maps/", out, outsize);
        return true;
	}
    else if (!q_strcasecmp(extension, "wav"))
	{
        CL_ManualDownloadSetPrefixedName(filename, "sound/", out, outsize);
        return true;
	}
    else if (!q_strcasecmp(extension, "loc"))
	{
        CL_ManualDownloadSetPrefixedName(filename, "locs/", out, outsize);
        return true;
	}
    else if (!q_strcasecmp(extension, "mdl"))
	{
        CL_ManualDownloadSetPrefixedName(filename, "progs/", out, outsize);
        return true;
	}

    Con_Printf("Unsupported file extension. Use bsp, lit, loc, mdl, or wav extensions\n");
    return false;
}

static qboolean CL_ManualDownloadAddMirror(const cvar_t *url, qboolean mirror_active, qboolean require_active_check, const char **urls, int *url_count, int max_urls)
{
	if (!url->string || !url->string[0])
		return false;
	if (require_active_check && !mirror_active)
		return false;
	if (*url_count >= max_urls)
		return false;

	urls[(*url_count)++] = url->string;
	return true;
}

void CL_ManualDownload_f (const char* filename)
{
    char prefixedArg[MAX_OSPATH];
	char mapbase[MAX_QPATH];
	char mapstem[MAX_OSPATH];
    const char *urls[2];
    int url_count = 0;
	int i;
    qboolean require_active_check;
    qboolean isNeitherWebDownloadServerSet;
	qboolean is_map;
	qboolean primary_exists;

	if (Cmd_Argc() != 2)
	{
		Con_Printf("download <filename|ctf|ra> : filename with an extension (bsp, lit, loc, mdl, or wav)\n");
		return;
	}

	if (*filename == '*')
		return;    //don't download these...
	if (CL_AsyncDownload_IsActive() || cls.download.active || curl_download_active)
	{
		Con_Printf("A download is already active\n");
		return;    //block while we're already downloading something
	}

	if (!CL_ManualDownloadNormalizeName(filename, prefixedArg, sizeof(prefixedArg)))
		return;

	if (!CL_DownloadNameIsValid(prefixedArg))
	{
		Con_Printf("Unsupported download path\n");
		return;
	}

    if (strlen(prefixedArg) >= sizeof(cls.download.current))
    {
        Con_Printf("Download path too long\n");
        return;
    }

	if (*cls.download.current && !strcmp(cls.download.current, prefixedArg))
		return;	//if the previous download failed, don't endlessly retry.

	is_map = !q_strcasecmp(COM_FileGetExtension(prefixedArg), "bsp");
	primary_exists = COM_FileExists(prefixedArg, NULL);
	if (primary_exists && !is_map)
	{
		Con_Printf("File already exists, download not attempted\n");
		return;
	}

    isNeitherWebDownloadServerSet = (cl_web_download_url.string == NULL || cl_web_download_url.string[0] == '\0') &&
		(cl_web_download_url2.string == NULL || cl_web_download_url2.string[0] == '\0');

	if (isNeitherWebDownloadServerSet)
	{
		Con_Printf("No web download servers are set\n");
		return;
	}

    require_active_check = (cls.state != ca_dedicated);

    if (require_active_check && !webcheck && !web2check)
	{
		Con_Printf("No web download servers are active\n");
		return;
	}

	CL_ManualDownloadAddMirror(&cl_web_download_url, webcheck, require_active_check, urls, &url_count, (int)countof(urls));
	CL_ManualDownloadAddMirror(&cl_web_download_url2, web2check, require_active_check, urls, &url_count, (int)countof(urls));

	if (url_count <= 0)
	{
		Con_Printf("No web download servers are active\n");
		return;
	}

	CL_ManualMapCompanions_Clear();
	if (is_map)
	{
		COM_StripExtension(prefixedArg, mapstem, sizeof(mapstem));
		COM_FileBase(prefixedArg, mapbase, sizeof(mapbase));
		if ((size_t)q_snprintf(manual_map_companions.filenames[0],
			sizeof(manual_map_companions.filenames[0]), "%s.lit", mapstem) >=
			sizeof(manual_map_companions.filenames[0]) ||
			(size_t)q_snprintf(manual_map_companions.filenames[1],
			sizeof(manual_map_companions.filenames[1]), "locs/%s.loc", mapbase) >=
			sizeof(manual_map_companions.filenames[1]))
		{
			Con_Printf("Map companion path too long\n");
			return;
		}

		manual_map_companions.active = true;
		manual_map_companions.url_count = url_count;
		for (i = 0; i < url_count; i++)
			q_strlcpy(manual_map_companions.urls[i], urls[i],
				sizeof(manual_map_companions.urls[i]));
	}

	if (primary_exists)
	{
		Con_Printf("Map already exists; checking for optional .lit and .loc files...\n");
		CL_ManualMapCompanions_StartNext();
		return;
	}

	Con_Printf("Attempting download, if found you will see progress below...\n");
	if (!CL_AsyncDownload_Start(prefixedArg, urls, url_count, false, NULL, false, false, NULL))
		CL_ManualMapCompanions_Clear();
}

/* A held mega has no respawn clock until its holder rots back to 100.
 * Track the holder from //tinfo: the closest superhealth player at the
 * pickup spot, then their health relative to the peak seen while held. */
static void CL_UpdateMegaHolder (struct itemtimer_s *timer)
{
	scoreboard_t *s;

	timer->held_fraction = 0;
	if (timer->holder < 0 || !timer->timername ||
		(q_strcasecmp(timer->timername, "mega") && q_strcasecmp(timer->timername, "mh")))
		return;

	if (!timer->holder)
	{
		float best = 160 * 160;
		int i;
		/* Holder lookup only right after pickup; later sends (the 20s respawn
		 * countdown) would otherwise latch onto an unrelated rotting player. */
		if (cl.time - timer->start > 2.0)
		{
			timer->holder = -1;
			return;
		}
		for (i = 0; i < cl.maxclients; i++)
		{
			vec3_t delta;
			float dist;
			s = &cl.scores[i];
			if (!s->name[0] || s->tinfo.time <= cl.time ||
				!(s->tinfo.items & IT_SUPERHEALTH) || s->tinfo.health <= 100)
				continue;
			VectorSubtract(s->tinfo.origin, timer->origin, delta);
			dist = DotProduct(delta, delta);
			if (dist < best)
			{
				best = dist;
				timer->holder = i + 1;
			}
		}
		if (!timer->holder)
			return;
	}

	if (timer->holder > cl.maxclients)
	{
		timer->holder = -1;
		return;
	}
	s = &cl.scores[timer->holder - 1];
	/* //tinfo is sent on change: a still holder during the 5s rot delay can
	 * outlive the 5s freshness window, so keep showing the last known value. */
	if (!s->name[0] || !(s->tinfo.items & IT_SUPERHEALTH) || s->tinfo.health <= 100)
	{
		timer->holder = -1;
		return;
	}
	timer->holder_peak = q_max(timer->holder_peak, s->tinfo.health);
	if (timer->holder_peak > 100)
		timer->held_fraction = CLAMP(0.0f, (s->tinfo.health - 100) / (timer->holder_peak - 100), 1.0f);
}

/* Keep the item clock independent of which HUD/renderer passes are enabled. */
static void CL_UpdateItemTimers (void)
{
	struct itemtimer_s *timer;
	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		double delta = cl.time - timer->last_update;
		/* The elapsed interval belongs to the previous frame's pause state.
		 * Counting the new state too adds an extra interval on every pause. */
		if (delta > 0 && timer->was_paused)
		{
			timer->start += delta;
			timer->end += delta;
		}
		timer->last_update = cl.time;
		timer->was_paused = cl.paused || cl.match_pause_time > 0;
		CL_UpdateMegaHolder (timer);
	}
}

/*
===============
CL_ReadFromServer

Read all incoming data from the server
===============
*/
extern cvar_t host_timescale;
extern cvar_t host_framerate;

/* Keep cl.time bounded by received snapshot times before stamping outgoing
 * moves (mirroring CL_LerpPoint's clamp without touching netgraph counters). */
static void CL_ClampClientTimeToSnapshots (qboolean is_render_frame)
{
	double f = cl.mtime[0] - cl.mtime[1];
	double frac;

	if (cls.demoplayback || cls.timedemo || sv.active || cl.mtime[0] <= 0.0)
		return;
	if (!f)
	{
		cl.time = cl.mtime[0];
		return;
	}
	if (f > 0.1)
		f = 0.1;
	frac = (cl.time - (cl.mtime[0] - f)) / f;
	if (frac < -0.01)
		cl.time = cl.mtime[0] - f;
	else if (frac > 1.01)
	{
		if (is_render_frame && netdiag_active)
			NetDiag_Starved ();
		cl.time = cl.mtime[0];
	}
}

void CL_AdvanceClientTime (qboolean update_oldtime)
{
	if (cls.demoplayback)
	{
		if (update_oldtime)
			CL_AdvanceTime(); // woods (iw) #democontrols
		return;
	}

	if (cl_lowlatency.value > 0 && !sv.active)
	{
		double dt = (cl_last_advance_realtime > 0.0 && realtime >= cl_last_advance_realtime)
			? (realtime - cl_last_advance_realtime) : host_frametime;
		if (dt > 0.2)
			dt = host_frametime;
		cl_last_advance_realtime = realtime;
		if (host_timescale.value > 0)
			dt *= host_timescale.value;
		else if (host_framerate.value > 0)
			dt = host_framerate.value;
		if (update_oldtime)
		{
			/* Rendered frames must see the full elapsed time since the previous
			 * rendered frame, even when sub-frame wakeups advanced cl.time. */
			if (cl_last_render_time > 0.0 && fabs (cl.time - cl_last_render_time) <= 0.5)
				cl.oldtime = cl_last_render_time;
			else
				cl.oldtime = cl.time;
		}
		cl.time += dt;
		if (update_oldtime)
			cl_last_render_time = cl.time;
	}
	else
	{
		cl_last_advance_realtime = realtime;
		if (update_oldtime)
			cl.oldtime = cl.time;
		cl.time += host_frametime;
		if (update_oldtime)
			cl_last_render_time = cl.time;
	}
}

int CL_ReadFromServerPackets (qboolean advance_time, qboolean update_oldtime)
{
	int			ret;

	if (advance_time)
	{
		CL_AdvanceClientTime (update_oldtime);
		if (!cls.demoplayback && netdiag_active) // woods #netgraph -- start of this frame's socket reads
			NetDiag_ReadPass ();
	}

	do
	{
		ret = CL_GetMessage ();
		if (ret == -1)
			Host_Error ("CL_ReadFromServer: lost server connection");
		if (!ret)
			break;

		cl.last_received_message = realtime;
		CL_ParseServerMessage ();
	} while (ret && cls.state == ca_connected);

	if (!cls.demoplayback && !sv.active && cls.state == ca_connected)
		NET_QSocketResetReadEvent ();

	if (advance_time && cl_lowlatency.value > 0 && !sv.active && !cls.demoplayback)
		CL_ClampClientTimeToSnapshots (update_oldtime);

	CL_SysinfoFrame();

	if (cls.download.active && cls.download.chunked)
		DLC_RequestDownloadChunks();

	if (cls.netdrops_request_time && realtime - cls.netdrops_request_time > 2.0) // woods - no netdrops reply received
	{
		cls.netdrops_request_time = 0;
		Con_Printf("netdrops: no response from server\n");
	}
	return 0;
}

int CL_FinishReadFromServer (void)
{
	extern int	num_temp_entities; //johnfitz
	int			num_beams = 0; //johnfitz
	int			num_dlights = 0; //johnfitz
	beam_t		*b; //johnfitz
	dlight_t	*l; //johnfitz
	int			i; //johnfitz

	PR_SwitchQCVM(&cl.qcvm);
	CL_RelinkEntities ();
	CL_UpdateItemTimers ();
	CL_CalcCrouch ();
	CL_UpdateTEnts ();
	PR_SwitchQCVM(NULL);

	if (!cls.demoplayback)
		cl_last_render_time = cl.time;

//johnfitz -- devstats

	//visedicts
	if (cl_numvisedicts > 256 && dev_peakstats.visedicts <= 256)
		Con_DWarning ("%i visedicts exceeds standard limit of 256.\n", cl_numvisedicts);
	dev_stats.visedicts = cl_numvisedicts;
	dev_peakstats.visedicts = q_max(cl_numvisedicts, dev_peakstats.visedicts);

	//temp entities
	if (num_temp_entities > 64 && dev_peakstats.tempents <= 64)
		Con_DWarning ("%i tempentities exceeds standard limit of 64 (max = %d).\n", num_temp_entities, MAX_TEMP_ENTITIES);
	dev_stats.tempents = num_temp_entities;
	dev_peakstats.tempents = q_max(num_temp_entities, dev_peakstats.tempents);

	//beams
	for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
		if (b->model && (cls.demoplayback ? b->starttime <= cl.time : true) && b->endtime >= cl.time) // woods (iw) #democontrols
			num_beams++;
	if (num_beams > 24 && dev_peakstats.beams <= 24)
		Con_DWarning ("%i beams exceeded standard limit of 24 (max = %d).\n", num_beams, MAX_BEAMS);
	dev_stats.beams = num_beams;
	dev_peakstats.beams = q_max(num_beams, dev_peakstats.beams);

	//dlights
	for (i=0, l=cl_dlights ; i<MAX_DLIGHTS ; i++, l++)
		if (l->die >= cl.time && (cls.demoplayback ? l->spawn <= cl.mtime[0] : true) && l->radius) // woods (iw) #democontrols
			num_dlights++;
	if (num_dlights > 32 && dev_peakstats.dlights <= 32)
		Con_DWarning ("%i dlights exceeded standard limit of 32 (max = %d).\n", num_dlights, MAX_DLIGHTS);
	dev_stats.dlights = num_dlights;
	dev_peakstats.dlights = q_max(num_dlights, dev_peakstats.dlights);

	return 0;
}

int CL_ReadFromServer (void)
{
	CL_ReadFromServerPackets (true, true);
	return CL_FinishReadFromServer ();
}

void CL_FlushReliable (void)
{
	if (cls.state != ca_connected || cls.demoplayback)
		return;
	if (!cls.message.cursize)
		return;
	if (!NET_CanSendMessage (cls.netcon))
		return;
	if (NET_SendMessage (cls.netcon, &cls.message) == -1)
		Host_Error ("CL_FlushReliable: lost server connection");
	SZ_Clear (&cls.message);
}

/*
===============================================================================

cl_lowlatency 2: time sends so moves reach the server just before it reads them

A move's send -> ack time is RTT plus however long it sat in the server's
socket. Sends are steered against snapshot arrivals, so while locked that time
always equals the lead we aimed for, whatever the RTT is doing: it can't be used
to correct the RTT. Only these say anything about it:
 - a sample below the estimate, as a sample can't be shorter than the RTT
 - moves missing the tick they were aimed at
 - sweeping the send phase over a whole tick and keeping the shortest sample

===============================================================================
*/

static void CL_PhaseRequestSweep (double wall_now)
{
	double when = q_max (wall_now, cl_phase.sweep_wall + 2.0);

	if (!cl_phase.sweeping && !cl_phase.sweep_pending && cl_phase.sweep_next_wall > when)
		cl_phase.sweep_next_wall = when;
}

static void CL_PhaseSetArm (cl_phase_arm_t arm, double wall_now)
{
	cl_phase.arm = arm;
	cl_phase.arm_ticks = 0;
	cl_phase.arm_misses = 0;
	cl_phase.arm_margin = 0.0;
	/* Let moves sent under the previous arm clear the wire first. */
	cl_phase.arm_wall = wall_now + cl_phase.pext_est_rtt + 0.25;
}

/* Two late moves close together mean the margin is too thin for this link. One
 * on its own is more likely a lost packet, which no margin can save. */
static void CL_PhaseAdaptMargin (qboolean late, double cmd_wall, double wall_now)
{
	if (late)
	{
		qboolean repeated = cl_phase.late_recent > 0;

		cl_phase.late_recent = CL_PHASE_CLEAN_TICKS;
		if (!repeated || cmd_wall <= cl_phase.extra_wall)
			return;
		cl_phase.extra_wall = wall_now;
		/* Rule out a stale RTT before paying for more margin. */
		if (wall_now - cl_phase.sweep_wall > 10.0)
			CL_PhaseRequestSweep (wall_now);
		else
			cl_phase.extra_margin += CL_PHASE_EXTRA_STEP;	// capped where it is used
	}
	else if (cl_phase.late_recent > 0)
		cl_phase.late_recent--;
	else
		cl_phase.extra_margin = q_max (0.0, cl_phase.extra_margin - CL_PHASE_EXTRA_DECAY);
}

/* When ticks keep going without a fresh move despite the full margin, measure
 * the alternatives on this link and keep whichever delivers best. Plain loss
 * hits all of them alike, so it settles on steering with the thin margin. */
static void CL_PhaseScoreTick (qboolean missed, double wall_now)
{
	double cost, best;

	if (cl_phase.arm >= PHASE_ARM_HOLD_WIDE && wall_now >= cl_phase.hold_until)
	{
		if (cl_phase.arm == PHASE_ARM_HOLD_FREE)
			cl_phase.extra_margin = 0.0;
		cl_phase.late_recent = 0;
		CL_PhaseSetArm (PHASE_ARM_ADAPT, wall_now);
	}
	if (wall_now < cl_phase.arm_wall)
		return;
	cl_phase.arm_ticks++;
	if (missed)
		cl_phase.arm_misses++;
	cl_phase.arm_margin += (cl_phase.arm == PHASE_ARM_TRY_FREE) ? 0.5 * cl_phase.locked_dt : cl_phase.margin;

	/* While ticks are still to come this is the least it can end up costing, so
	 * a trial that is already beaten needn't run its course. */
	cost = cl_phase.arm_margin / cl_phase.arm_ticks +
		CL_PHASE_MISS_COST * cl_phase.arm_misses / CL_PHASE_TRIAL_TICKS;
	best = cl_phase.wide_cost;
	if (cl_phase.arm == PHASE_ARM_TRY_FREE)
		best = q_min (best, cl_phase.tight_cost);
	if (cl_phase.arm_ticks < CL_PHASE_TRIAL_TICKS &&
		!((cl_phase.arm == PHASE_ARM_TRY_TIGHT || cl_phase.arm == PHASE_ARM_TRY_FREE) && cost > best))
		return;

	switch (cl_phase.arm)
	{
	case PHASE_ARM_ADAPT:
		if (cl_phase.arm_misses < (cl_phase.margin_capped ? CL_PHASE_CAPPED_MISSES : CL_PHASE_TRIAL_MISSES))
		{
			cl_phase.bad_windows = 0;
			if (++cl_phase.good_windows >= 15)
				cl_phase.hold_time = 0.0;
		}
		else
		{
			cl_phase.good_windows = 0;
			if (cl_phase.margin_capped || ++cl_phase.bad_windows >= 2)
			{
				cl_phase.bad_windows = 0;
				cl_phase.wide_cost = cost;
				CL_PhaseSetArm (PHASE_ARM_TRY_TIGHT, wall_now);
				return;
			}
		}
		break;
	case PHASE_ARM_TRY_TIGHT:
		cl_phase.tight_cost = cost;
		CL_PhaseSetArm (PHASE_ARM_TRY_FREE, wall_now);
		return;
	case PHASE_ARM_TRY_FREE:
		cl_phase.hold_time = CLAMP (CL_PHASE_HOLD_MIN, cl_phase.hold_time * 2.0, CL_PHASE_HOLD_MAX);
		cl_phase.hold_until = wall_now + cl_phase.hold_time;
		if (cost < best)
		{
			cl_phase.total_fallbacks++;
			CL_PhaseSetArm (PHASE_ARM_HOLD_FREE, wall_now);
		}
		else if (cl_phase.tight_cost <= cl_phase.wide_cost)
		{
			cl_phase.extra_margin = 0.0;
			CL_PhaseSetArm (PHASE_ARM_HOLD_TIGHT, wall_now);
		}
		else
			CL_PhaseSetArm (PHASE_ARM_HOLD_WIDE, wall_now);
		return;
	default:
		break;
	}
	cl_phase.arm_ticks = 0;
	cl_phase.arm_misses = 0;
	cl_phase.arm_margin = 0.0;
}

/* Called once per new server tick, after its move ack. */
static void CL_PhaseJudgeTick (double wall_now, qboolean consecutive)
{
	int next = cl_phase.last_acked_seq + 1;
	int slot = next & CL_PHASE_CMD_MASK;
	qboolean missed = cl_phase.last_acked_seq <= cl_phase.tick_acked_seq;
	qboolean steering, late;

	cl_phase.tick_acked_seq = cl_phase.last_acked_seq;
	if (!consecutive || cl_phase.last_acked_seq <= 0 || cl_phase.net_interval <= 0.0 ||
		wall_now - cl_phase.status_wall > 0.25)
		return;
	/* A client frame hitch starves the tick however sends are scheduled. */
	if (wall_now - cl_phase.cmd_send_wall[cl_phase.last_sent_seq & CL_PHASE_CMD_MASK] > 1.75 * cl_phase.net_interval ||
		(cl_phase.last_hitch_wall > 0.0 &&
		 wall_now - cl_phase.last_hitch_wall < cl_phase.pext_est_rtt + 2.0 * cl_phase.srv_interval))
		return;

	if (cl_phase.stat_mode != (int)cl_lowlatency.value || cl_phase.stat_ticks >= 4096)
	{
		int keep = (cl_phase.stat_mode == (int)cl_lowlatency.value) ? 2 : 0;
		cl_phase.stat_ticks = keep ? cl_phase.stat_ticks / keep : 0;
		cl_phase.stat_misses = keep ? cl_phase.stat_misses / keep : 0;
		cl_phase.stat_mode = (int)cl_lowlatency.value;
	}
	cl_phase.stat_ticks++;
	if (missed)
		cl_phase.stat_misses++;

	steering = cl_phase.status == PHASE_LOCKED || cl_phase.status == PHASE_ACQUIRING;
	if (!steering && cl_phase.status != PHASE_OFF_FALLBACK)
		return;

	/* Was the next move sent on target for this tick, yet not read by it? */
	late = cl_phase.cmd_send_seq[slot] == next &&
		cl_phase.cmd_send_state[slot] == PHASE_CMD_LOCKED &&
		cl_phase.cmd_send_wall[slot] > cl_phase.pext_step_wall &&
		wall_now - cl_phase.cmd_send_wall[slot] >= cl_phase.cmd_send_lead[slot] - 0.5 * cl_phase.locked_dt;

	if (steering && cl_phase.arm == PHASE_ARM_ADAPT)
		CL_PhaseAdaptMargin (late, cl_phase.cmd_send_wall[slot], wall_now);
	CL_PhaseScoreTick (missed, wall_now);
}

/* PEXT2 callers must pass the snapshot's move ack to CL_NoteCmdAck first. */
void CL_NoteServerSnapshot (double svtime, double wall_now)
{
	qboolean consecutive = false, fresh;

	if (cls.demoplayback || sv.active)
		return;

	fresh = cl_phase.last_snap_wall > 0.0 && svtime > cl_phase.last_snap_svtime;
	if (fresh)
	{
		double dt_sv = svtime - cl_phase.last_snap_svtime;
		double dt_wall = wall_now - cl_phase.last_snap_wall;

		if (dt_sv >= 0.005 && dt_sv <= 0.100 && dt_wall >= 0.002 && dt_wall <= 0.250)
		{
			double interval = cl_phase.srv_interval;
			int ticks = (interval > 0.0) ? (int)(dt_sv / interval + 0.5) : 0;
			/* Server time is sent as a float, whose steps reach 2 ms after 4.5
			 * hours on a map and 4 ms after 9. That rounding isn't jitter. */
			double grain = nextafterf ((float)svtime, INFINITY) - (float)svtime;

			if (interval <= 0.0)
			{
				cl_phase.srv_interval = dt_sv;
				cl_phase.snap_jitter = 0.0005;
				cl_phase.stable_snaps = 1;
			}
			/* A gap of a few whole ticks is lost snapshots, unless it keeps up. */
			else if (ticks >= 1 && ticks <= 4 && fabs (dt_sv - ticks * interval) <= interval * 0.15 + grain &&
				(ticks == 1 || ++cl_phase.skipped_snaps < 4))
			{
				double jitter = CLAMP (0.0, fabs (dt_wall - dt_sv) - grain, 0.015);
				double blend = (grain > 0.0005) ? 0.1 * 0.0005 / grain : 0.1;
				cl_phase.srv_interval = interval + (dt_sv / ticks - interval) * blend;
				/* Asymmetric EMA: react quickly to jitter spikes and decay slowly
				 * so genuinely jittery links do not flicker steering on during brief
				 * calm runs and park sends near the tick cliff. */
				if (jitter > cl_phase.snap_jitter)
					cl_phase.snap_jitter = cl_phase.snap_jitter * 0.85 + jitter * 0.15;
				else
					cl_phase.snap_jitter = cl_phase.snap_jitter * 0.98 + jitter * 0.02;
				if (cl_phase.stable_snaps < 64)
					cl_phase.stable_snaps++;
				if (ticks == 1)
				{
					cl_phase.skipped_snaps = 0;
					consecutive = true;
				}
			}
			else
			{
				cl_phase.srv_interval = dt_sv;
				cl_phase.stable_snaps = 1;
				cl_phase.skipped_snaps = 0;
			}
		}
		else if (dt_sv > 0.250 || dt_wall > 0.500)
		{
			cl_phase.stable_snaps = 0;
		}

		/* Separate thresholds, or a borderline link flips steering constantly
		 * and spends its time re-acquiring. */
		if (!cl_phase.jitter_veto && cl_phase.snap_jitter > CL_PHASE_JITTER_OFF)
		{
			cl_phase.jitter_veto = true;
			cl_phase.jitter_veto_wall = wall_now;
		}
		else if (cl_phase.jitter_veto && cl_phase.snap_jitter < CL_PHASE_JITTER_ON &&
			wall_now - cl_phase.jitter_veto_wall >= CL_PHASE_JITTER_HOLD)
			cl_phase.jitter_veto = false;
	}

	cl_phase.last_snap_svtime = svtime;
	cl_phase.last_snap_wall = wall_now;
	if (fresh)
		CL_PhaseJudgeTick (wall_now, consecutive);
}

void CL_NoteCmdSent (int seq, double wall_now)
{
	int slot;

	if (cls.demoplayback || sv.active || seq <= 0)
		return;
	slot = cl_phase.last_sent_seq & CL_PHASE_CMD_MASK;
	if (cl_phase.last_sent_seq > 0 && cl_phase.net_interval > 0.0 &&
		wall_now - cl_phase.cmd_send_wall[slot] > 1.75 * cl_phase.net_interval)
		cl_phase.last_hitch_wall = wall_now;
	slot = seq & CL_PHASE_CMD_MASK;
	cl_phase.cmd_send_seq[slot] = seq;
	cl_phase.cmd_send_wall[slot] = wall_now;
	cl_phase.cmd_send_lead[slot] = 0.0;
	cl_phase.cmd_send_state[slot] = PHASE_CMD_FREE;
	cl_phase.last_sent_seq = seq;
}

void CL_NoteCmdAck (int seq, double wall_now)
{
	int slot;
	double sample;

	if (cls.demoplayback || sv.active || seq <= cl_phase.last_acked_seq)
		return;
	cl_phase.last_acked_seq = seq;

	slot = seq & CL_PHASE_CMD_MASK;
	if (cl_phase.cmd_send_seq[slot] != seq || cl_phase.cmd_send_wall[slot] <= 0.0)
		return;

	sample = wall_now - cl_phase.cmd_send_wall[slot];
	if (sample < 0.0 || sample > 1.0)
		return;

	if (cl_phase.pext_est_rtt <= 0.0)
	{
		double ack_rtt = cls.netcon ? NET_QSocketGetMinAckRTT (cls.netcon, wall_now, 30.0) : 0.0;
		cl_phase.pext_est_rtt = (ack_rtt > 0.0 && ack_rtt < sample) ? ack_rtt : sample;
		cl_phase.pext_cliff_streak = 0;
	}
	else if (sample < cl_phase.pext_est_rtt)
	{
		/* A drop this big on a locked move means the ping fell. The sample only
		 * bounds it, so measure where it went. */
		if (cl_phase.cmd_send_state[slot] == PHASE_CMD_LOCKED && cl_phase.pext_est_rtt - sample > 0.0020)
			CL_PhaseRequestSweep (wall_now);
		cl_phase.pext_est_rtt = sample;
		cl_phase.pext_cliff_streak = 0;
	}
	else if (cl_phase.cmd_send_state[slot] == PHASE_CMD_LOCKED &&
		cl_phase.cmd_send_wall[slot] > cl_phase.pext_step_wall &&
		sample - cl_phase.cmd_send_lead[slot] >= 0.5 * cl_phase.locked_dt)
	{
		/* Read a tick later than aimed for. Three in a row means the RTT or the
		 * server's work time rose: step up, then measure it properly. */
		if (++cl_phase.pext_cliff_streak >= 3)
		{
			cl_phase.pext_est_rtt += 0.003;
			cl_phase.pext_cliff_streak = 0;
			cl_phase.pext_step_wall = wall_now;
			cl_phase.phase_locked = false;
			CL_PhaseRequestSweep (wall_now);
		}
	}
	else
	{
		cl_phase.pext_cliff_streak = 0;
	}
	cl_phase.pext_est_wall = wall_now;

	if (cl_phase.cmd_send_state[slot] == PHASE_CMD_SWEEP)
	{
		cl_phase.sweep_min = q_min (cl_phase.sweep_min, sample);
		cl_phase.sweep_samples++;
	}
	if (cl_phase.sweep_pending && seq >= cl_phase.sweep_last_seq)
	{
		cl_phase.sweep_pending = false;
		if (cl_phase.sweep_samples >= 8)
		{
			if (fabs (cl_phase.sweep_min - cl_phase.pext_est_rtt) > q_max (0.001, 2.0 * cl_phase.snap_jitter))
				cl_phase.sweep_next_wall = wall_now + CL_PHASE_SWEEP_SOON;
			cl_phase.pext_est_rtt = cl_phase.sweep_min;
			cl_phase.pext_step_wall = wall_now;
			cl_phase.pext_cliff_streak = 0;
		}
		else
			cl_phase.sweep_next_wall = wall_now + CL_PHASE_SWEEP_SOON;
	}
}

/* Not steering. Steering aims close to the tick, and if the server ticks at
 * exactly our send rate that is where sends would stay, so when giving up on
 * precise timing slide them to mid-tick before running free. */
static double CL_PhaseIdle (cl_phase_status_t status)
{
	qboolean gave_up = status == PHASE_OFF_JITTER || status == PHASE_OFF_FALLBACK;
	double corr;

	if (gave_up && cl_phase.status >= PHASE_CALIBRATING)
	{
		double wait = cl_phase.margin + (cl_phase.sweeping ? cl_phase.sweep_swept : 0.0);
		wait -= floor (wait / cl_phase.locked_dt) * cl_phase.locked_dt;
		cl_phase.release_shift = 0.5 * cl_phase.locked_dt - wait;
	}
	else if (!gave_up)
		cl_phase.release_shift = 0.0;
	if (cl_phase.sweeping || cl_phase.sweep_pending)
	{
		/* An interrupted sweep has to start over. */
		cl_phase.sweeping = cl_phase.sweep_pending = false;
		cl_phase.sweep_next_wall = 0.0;
	}
	cl_phase.status = status;

	corr = CLAMP (-0.0015, cl_phase.release_shift, 0.0015);
	cl_phase.release_shift -= corr;
	return corr;
}

double CL_ComputeSendPhaseCorrection (double send_wall, double net_interval)
{
	double srv_dt, locked_dt, ratio, rtt, margin, cap, rem, target_phase, actual_phase, err, freq_comp;
	int mult, slot;

	cl_phase.phase_locked = false;
	cl_phase.net_interval = net_interval;
	cl_phase.status_wall = send_wall;

	/* Phase steering requires cl_lowlatency >= 2 AND closed-loop PEXT2 move
	 * acks. Snapshot arrival reflects SV_SendClientMessages() (after server
	 * physics T_work), not SV_RunClients() input read time; PEXT2 move acks
	 * measure RTT + T_work + w2srv directly and absorb busy-server T_work via
	 * cliff recovery, whereas classic NQ has no per-move ack feedback. */
	if (cl_lowlatency.value < 2)
		return CL_PhaseIdle (PHASE_OFF_MODE);
	if (sv.active || cls.demoplayback || cls.state != ca_connected || cls.signon != SIGNONS)
		return CL_PhaseIdle (PHASE_OFF_SESSION);
	if (CL_GetActiveLagDelay () > 0.0 || CL_HasQueuedLagMoves ())
		return CL_PhaseIdle (PHASE_OFF_LAG);
	if (net_interval <= 0.004)
		return CL_PhaseIdle (PHASE_OFF_SENDRATE);
	if (cl_phase.stable_snaps < 8)
		return CL_PhaseIdle (PHASE_OFF_WARMUP);
	if (send_wall < cl_phase.last_snap_wall || send_wall - cl_phase.last_snap_wall > 0.25)
		return CL_PhaseIdle (PHASE_OFF_STALLED);

	srv_dt = cl_phase.srv_interval;
	if (srv_dt < 0.005 || srv_dt > 0.100)
		return CL_PhaseIdle (PHASE_OFF_SRVRATE);

	/* Only phase-lock when client send cadence matches the server tickrate
	 * (1:1, e.g. 72 Hz -> 72 Hz) or an exact 2x harmonic (e.g. 144 Hz -> 72 Hz). */
	ratio = srv_dt / net_interval;
	mult = (int)(ratio + 0.5);
	if (mult < 1 || mult > 2 || fabs (ratio - (double)mult) > 0.06 * (double)mult)
		return CL_PhaseIdle (PHASE_OFF_RATIO);

	locked_dt = srv_dt / (double)mult;
	cl_phase.locked_dt = locked_dt;

	/* Require recent PEXT2 closed-loop RTT+T_work tracking (valid for 4 s). */
	rtt = cl_phase.pext_est_rtt;
	if (rtt <= 0.0 || rtt > 0.500 || send_wall < cl_phase.pext_est_wall ||
		send_wall - cl_phase.pext_est_wall > 4.0)
		return CL_PhaseIdle (PHASE_OFF_NOACKS);

	/* On a link this jittery, steering skips more server ticks than
	 * free-running sends. */
	if (cl_phase.jitter_veto)
		return CL_PhaseIdle (PHASE_OFF_JITTER);
	if (cl_phase.arm == PHASE_ARM_TRY_FREE || cl_phase.arm == PHASE_ARM_HOLD_FREE)
		return CL_PhaseIdle (PHASE_OFF_FALLBACK);

	/* Target arrival just before SV_RunClients() with jitter headroom so
	 * packets do not sit in the server UDP buffer nor slip past the tick. */
	cap = q_min (CL_PHASE_MARGIN_MAX, locked_dt * CL_PHASE_MARGIN_FRAC);
	margin = CLAMP (CL_PHASE_MARGIN_MIN, CL_PHASE_MARGIN_MIN + 3.0 * cl_phase.snap_jitter, cap);
	if (cl_phase.arm != PHASE_ARM_TRY_TIGHT && cl_phase.arm != PHASE_ARM_HOLD_TIGHT)
	{
		if (mult == 1)	// at twice the tickrate a late move has a fresh one ahead of it
			cap = locked_dt * CL_PHASE_MARGIN_WIDE;
		/* Cap the total, not what was learned: snapshot jitter comes and goes,
		 * and the late moves are still there when it does. */
		cl_phase.extra_margin = CLAMP (0.0, cl_phase.extra_margin, cap - q_min (cap, CL_PHASE_MARGIN_MIN));
		margin = q_min (cap, margin + cl_phase.extra_margin);
		cl_phase.margin_capped = (margin > cap - 0.00005);
	}
	cl_phase.margin = margin;

	/* Feed-forward frequency match (net_interval - locked_dt) eliminates
	 * steady-state phase lag when server ticrate drifts slightly from 72 Hz. */
	freq_comp = net_interval - locked_dt;

	slot = cl_phase.last_sent_seq & CL_PHASE_CMD_MASK;
	if (cl_phase.last_sent_seq <= 0 || cl_phase.cmd_send_seq[slot] != cl_phase.last_sent_seq ||
		fabs (send_wall - cl_phase.cmd_send_wall[slot]) >= 0.004)
		slot = -1;

	if (cl_phase.sweep_pending && send_wall - cl_phase.sweep_wall > 1.0 + rtt)
	{
		cl_phase.sweep_pending = false;
		cl_phase.sweep_next_wall = send_wall + CL_PHASE_SWEEP_SOON;
	}
	if (!cl_phase.sweeping && !cl_phase.sweep_pending &&
		cl_phase.arm != PHASE_ARM_TRY_TIGHT && send_wall >= cl_phase.sweep_next_wall)
	{
		cl_phase.sweeping = true;
		cl_phase.sweep_swept = 0.0;
		cl_phase.sweep_min = 1.0;
		cl_phase.sweep_samples = 0;
	}
	if (cl_phase.sweeping)
	{
		/* Send slightly early each time, so every server tick still gets a move. */
		double step = CLAMP (CL_PHASE_SWEEP_STEP / mult, locked_dt / 28.0, 0.0010);

		cl_phase.status = PHASE_CALIBRATING;
		if (slot >= 0)
			cl_phase.cmd_send_state[slot] = PHASE_CMD_SWEEP;
		cl_phase.sweep_swept += step;
		if (cl_phase.sweep_swept >= locked_dt * CL_PHASE_SWEEP_SPAN)
		{
			cl_phase.sweeping = false;
			cl_phase.sweep_pending = true;
			cl_phase.sweep_last_seq = cl_phase.last_sent_seq;
			cl_phase.sweep_wall = send_wall;
			cl_phase.sweep_next_wall = send_wall + CL_PHASE_SWEEP_PERIOD;
		}
		return CLAMP (-0.0015, freq_comp + step, 0.0015);
	}

	rem = fmod (rtt + margin, locked_dt);
	target_phase = locked_dt - rem;
	if (target_phase >= locked_dt)
		target_phase -= locked_dt;

	actual_phase = fmod (send_wall - cl_phase.last_snap_wall, locked_dt);
	err = actual_phase - target_phase;
	if (err > 0.5 * locked_dt)
		err -= locked_dt;
	else if (err <= -0.5 * locked_dt)
		err += locked_dt;

	cl_phase.err = err;
	cl_phase.phase_locked = (fabs (err) < CL_PHASE_LOCK_ERR);
	cl_phase.status = cl_phase.phase_locked ? PHASE_LOCKED : PHASE_ACQUIRING;
	if (cl_phase.phase_locked && slot >= 0)
	{
		cl_phase.cmd_send_state[slot] = PHASE_CMD_LOCKED;
		cl_phase.cmd_send_lead[slot] = rtt + margin;
	}
	if (++cl_phase.stat_sends >= 4096)
	{
		cl_phase.stat_sends /= 2;
		cl_phase.stat_locked /= 2;
	}
	if (cl_phase.phase_locked)
		cl_phase.stat_locked++;

	if (fabs (err) < 0.00015)
		err = 0.0;

	return CLAMP (-0.0015, freq_comp + err * 0.35, 0.0015);
}

/* Nothing is measured while the mode is 0, so what was learned before may be
 * stale. Start over, which also retries a link steering had given up on. */
void CL_LowLatency_f (cvar_t *var)
{
	(void)var;
	memset (&cl_phase, 0, sizeof (cl_phase));
}

/* cl_lowlatency_status: what the send scheduler is doing, and why */
static void CL_LowLatencyStatus_f (void)
{
	static const char *const names[] = {
		"OFF", "OFF", "OFF", "OFF", "WAITING", "WAITING", "OFF", "OFF", "OFF", "PAUSED", "FALLBACK",
		"CALIBRATING", "ACQUIRING", "LOCKED"};
	static const char *const reasons[] = {
		"cl_lowlatency is not 2", "needs a remote server", "synthetic lag is active", "send rate is too high",
		"waiting for steady server updates", "server updates stalled", "unsupported server tickrate",
		"send rate doesn't match the server tickrate", "server doesn't acknowledge moves (needs PEXT2)",
		"server updates arrive unevenly", NULL, NULL, NULL, NULL};
	double now = Sys_DoubleTime ();
	cl_phase_status_t status = cl_phase.status;
	const char *name, *reason;
	qboolean live, steering;

	Con_Printf ("low latency mode : %g\n", cl_lowlatency.value);
	if (cls.state != ca_connected || cls.demoplayback || sv.active || cls.signon != SIGNONS)
	{
		Con_Printf ("phase steering   : OFF (%s)\n", reasons[PHASE_OFF_SESSION]);
		return;
	}
	if (cl_lowlatency.value <= 0)
	{
		Con_Printf ("phase steering   : OFF (%s)\n", reasons[PHASE_OFF_MODE]);
		return;
	}

	live = cl_phase.net_interval > 0.0 && now - cl_phase.status_wall < 0.5;
	name = names[status];
	reason = reasons[status];
	if (!live)
	{
		name = "OFF";
		if (host_netinterval <= 0.f)
			reason = "host_maxfps 1 to 72 ties sending to rendering";
		else if (Host_IdleFrameInterval () > 0)
			reason = "cl_idlefps is limiting an idle, paused or background window";
		else if (host_timescale.value > 0 || host_framerate.value > 0)
			reason = "host_timescale or host_framerate is set";
		else
			reason = "rendering is slower than the send rate";
	}
	else if (status == PHASE_OFF_FALLBACK)
		reason = cl_phase.arm == PHASE_ARM_TRY_FREE ? "measuring delivery without steering" :
			"moves arrive more reliably without steering";
	if (reason)
		Con_Printf ("phase steering   : %s (%s)\n", name, reason);
	else
		Con_Printf ("phase steering   : %s\n", name);
	if (live && status == PHASE_OFF_FALLBACK && cl_phase.arm == PHASE_ARM_HOLD_FREE)
		Con_Printf ("next attempt     : %.0f s\n", q_max (0.0, cl_phase.hold_until - now));

	if (cl_phase.srv_interval > 0.0)
	{
		Con_Printf ("server tickrate  : %.1f Hz\n", 1.0 / cl_phase.srv_interval);
		Con_Printf ("snapshot jitter  : %.2f ms\n", cl_phase.snap_jitter * 1000.0);
	}
	steering = live && status >= PHASE_CALIBRATING;
	if (live)
		Con_Printf ("send rate        : %.1f Hz\n", 1.0 / (steering ? cl_phase.locked_dt : cl_phase.net_interval));
	if (cl_phase.pext_est_rtt > 0.0)
		Con_Printf ("estimated rtt    : %.2f ms\n", cl_phase.pext_est_rtt * 1000.0);
	if (steering)
	{
		Con_Printf ("safety margin    : %.2f ms (%.2f ms for late moves)\n", cl_phase.margin * 1000.0,
			(cl_phase.arm == PHASE_ARM_TRY_TIGHT || cl_phase.arm == PHASE_ARM_HOLD_TIGHT) ? 0.0 : cl_phase.extra_margin * 1000.0);
		if (status != PHASE_CALIBRATING)
			Con_Printf ("phase error      : %.2f ms\n", cl_phase.err * 1000.0);
		if (cl_phase.stat_sends)
			Con_Printf ("sends on target  : %.1f%%\n", 100.0 * cl_phase.stat_locked / cl_phase.stat_sends);
	}
	if (cl_phase.stat_ticks)
		Con_Printf ("missed ticks     : %.2f%% of %d\n", 100.0 * cl_phase.stat_misses / cl_phase.stat_ticks, cl_phase.stat_ticks);
	if (cl_phase.total_fallbacks)
		Con_Printf ("fallbacks        : %d\n", cl_phase.total_fallbacks);
}

/*
=================
CL_UpdateViewAngles

Spike: split from CL_SendCmd, to do clientside viewangle changes separately from outgoing packets.
=================
*/
void CL_AccumulateCmd (void)
{
	if (cls.signon == SIGNONS)
	{
		//basic keyboard looking
		CL_AdjustAngles ();

		//accumulate movement from other devices
		CL_BaseMove (&cl.pendingcmd, false);
		IN_Move (&cl.pendingcmd);
		CL_FinishMove(&cl.pendingcmd, false);
	}
	else
		cl.lastcmdtime = cl.mtime[0];
}

/*
=================
CL_SendCmd
=================
*/
void CL_SendCmd (void)
{
	usercmd_t		cmd;

	if (cls.state != ca_connected)
		return;

	// get basic movement from keyboard
	CL_BaseMove (&cmd, true);
	IN_Move (&cmd);
	CL_FinishMove(&cmd, true);

	if (cl.qcvm.extfuncs.CSQC_Input_Frame && !cl.qcvm.nogameaccess)
	{
		vec3_t prev_viewangles;
		VectorCopy(cl.viewangles, prev_viewangles);
		PR_SwitchQCVM(&cl.qcvm);
		PR_CSQC_SyncGlobals();
		PR_GetSetInputs(&cmd, true);
		PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_Input_Frame);
		PR_GetSetInputs(&cmd, false);
		PR_SwitchQCVM(NULL);
		// If CSQC turned the view directly (VF_CL_VIEWANGLES) without changing
		// input_angles, carry the new view angles into this command so the
		// server and prediction history see them on the same move.
		if (VectorCompare(cmd.viewangles, prev_viewangles) &&
			!VectorCompare(cl.viewangles, prev_viewangles))
		{
			int i;
			for (i = 0; i < 3; i++)
				if (isfinite(cl.viewangles[i]))
					cmd.viewangles[i] = cl.viewangles[i];
		}
	}

	if (CL_GetActiveLagDelay () <= 0.0) // woods #pqlag -- moves still queued from before lag was switched off go first
	{
		CL_FlushLagMoves();
		if (cls.state != ca_connected)
			return;	// the flush lost the connection
	}

	if (cls.signon == SIGNONS)
		CL_SendMove(&cmd);	// send the unreliable message
	else
	{
		CL_SendMove(NULL);
		cmd.seconds = 0;	//not sent, don't predict it either.
	}
	cl.pendingcmd.seconds = 0;
	cl.lastcmdtime = cmd.servertime;

	if (cls.demoplayback)
	{
		SZ_Clear (&cls.message);
		return;
	}

	DLC_RequestDownloadChunks();

// send the reliable message
	if (!cls.message.cursize)
		return;		// no message at all

	if (!NET_CanSendMessage (cls.netcon))
	{
		Con_DPrintf ("CL_SendCmd: can't send\n");
		return;
	}

	if (NET_SendMessage (cls.netcon, &cls.message) == -1)
		Host_Error ("CL_SendCmd: lost server connection");

	SZ_Clear (&cls.message);
}

/*
=============
CL_Tracepos_f -- johnfitz

display impact point of trace along VPN
=============
*/
void CL_Tracepos_f (void)
{
	vec3_t	v, w;

	if (cls.state != ca_connected || cls.signon < SIGNONS || !cl.worldmodel)
		return;	// TraceLine needs a spawned world (ca_connected can be mid-signon)

	VectorMA(r_refdef.vieworg, 8192.0, vpn, v);
	TraceLine(r_refdef.vieworg, v, 0, w);

	if (VectorLength(w) == 0)
		Con_Printf ("Tracepos: trace didn't hit anything\n");
	else
		Con_Printf ("Tracepos: (%i %i %i)\n", (int)w[0], (int)w[1], (int)w[2]);
}

vec3_t last_viewpos; // woods #setlast
vec3_t last_viewangles; // woods #setlast
qboolean has_last_viewpos; // woods #setlast

/*
=============
CL_Viewpos_f -- johnfitz

display client's position and angles
=============
*/
void CL_Viewpos_f (void)
{
	char buf[256];
	vec3_t laserpoint;
	if (cls.state != ca_connected)
		return;

	if (!cl.entities || cl.viewentity < 1 || cl.viewentity >= cl.num_entities)
		return; // matches the cl.entities[cl.viewentity] guards elsewhere (entity 0 is world); also covers pre-spawn when cl.entities is NULL

	// player position
	q_snprintf (buf, sizeof (buf),
		"(%.0f %.0f %.0f) %.0f %.0f %.0f",
		cl.entities[cl.viewentity].origin[0],
		cl.entities[cl.viewentity].origin[1],
		cl.entities[cl.viewentity].origin[2],
		cl.viewangles[PITCH],
		cl.viewangles[YAW],
		cl.viewangles[ROLL]
	);

	VectorCopy(cl.entities[cl.viewentity].origin, last_viewpos); // woods #setlast
	VectorCopy(cl.viewangles, last_viewangles); // woods #setlast
	has_last_viewpos = true; // woods #setlast

	Con_SafePrintf ("Player pos: %s\n", buf);

	if (Cmd_Argc () >= 2 && !q_strcasecmp (Cmd_Argv (1), "copy"))
		if (!Clipboard_SetText (buf))
			Con_SafePrintf ("Clipboard copy failed: %s\n", SDL_GetError ());

	if (SCR_GetLaserPoint (laserpoint))
		Con_SafePrintf ("Laserpoint pos: (%.0f %.0f %.0f)\n",
			laserpoint[0],
			laserpoint[1],
			laserpoint[2]
		);

	// camera position
	Con_SafePrintf ("Camera pos: (%.0f %.0f %.0f) %.0f %.0f %.0f\n",
		r_refdef.vieworg[0],
		r_refdef.vieworg[1],
		r_refdef.vieworg[2],
		r_refdef.viewangles[PITCH],
		r_refdef.viewangles[YAW],
		r_refdef.viewangles[ROLL]
	);

	// sun mangle
	Con_SafePrintf ("Sun mangle: %.0f %.0f %.0f\n",
		anglemod (r_refdef.viewangles[YAW] + 180.f),
		r_refdef.viewangles[PITCH],
		r_refdef.viewangles[ROLL]
	);
}

/*
===============
GetBspVersionString -- woods #entcopy -- get string representation of BSP version
===============
*/
static const char* GetBspVersionString(int version)
{
	switch (version)
	{
	case BSPVERSION:
		return "BSP29";
	case BSP2VERSION_2PSB:
		return "BSP2 (2PSB)";
	case BSP2VERSION_BSP2:
		return "BSP2";
	case BSPVERSION_QUAKE64:
		return "BSP64";
	default:
		return "Unknown";
	}
}

static qboolean Entdump_MakeUnique(char *out, size_t outsz, const char *map_lower) // woods #entcopy
{
    char candidate[MAX_OSPATH], full[MAX_OSPATH];

    /* 1) Try plain maps/<name>.ent */
    if ((size_t)q_snprintf(candidate, sizeof(candidate), "maps/%s.ent", map_lower) >= sizeof(candidate))
        return false;
    q_snprintf(full, sizeof(full), "%s/%s", com_gamedir, candidate);
    if (!(Sys_FileType(full) & FS_ENT_FILE)) { /* not present -> use it */
        q_strlcpy(out, candidate, outsz);
        return true;
    }

    /* 2) Try maps/<name> (n).ent, n = 1..99 */
    for (int i = 1; i < 100; ++i) {
        if ((size_t)q_snprintf(candidate, sizeof(candidate), "maps/%s(%d).ent", map_lower, i) >= sizeof(candidate))
            return false;
        q_snprintf(full, sizeof(full), "%s/%s", com_gamedir, candidate);
        if (!(Sys_FileType(full) & FS_ENT_FILE)) {
            q_strlcpy(out, candidate, outsz);
            return true;
        }
    }
    return false; /* too many duplicates */
}

/*
===============
CL_Entdump_f -- woods (source: github.com/alexey-lysiuk/quakespasm-exp) #entcopy
===============
*/
void CL_Entdump_f(void)
{
	if (Cmd_IsUntrusted()) // woods #remotecmd
	{
		Con_Printf("entdump: blocked a command from the server\n");
		return;
	}

	if (Cmd_Argc() < 2) // Handle case when no argument is given - use loaded map
	{
		if (!cl.worldmodel)
		{
			Con_Printf("no map loaded, cannot save .ent\n");
			return;
		}

		if (!cl.worldmodel->entities)
		{
			Con_Printf("no entities in current map\n");
			return;
		}

		char entfilename[MAX_OSPATH];
		char map_lower[MAX_QPATH];
		char full[MAX_OSPATH];
		q_strlcpy(map_lower, cl.mapname, sizeof(map_lower));
		for (char *p = map_lower; *p; ++p)
			*p = q_tolower(*p);
		if (!Entdump_MakeUnique(entfilename, sizeof(entfilename), map_lower)) {
			Con_Printf("could not form unique .ent path\n");
			return;
		}
		q_snprintf(full, sizeof(full), "%s/%s", com_gamedir, entfilename);
		if (!COM_WriteFile(entfilename, cl.worldmodel->entities, strlen(cl.worldmodel->entities)))
		{
			Con_Printf("couldn't save entities to %s\n", entfilename);
			return;
		}
		Con_Printf("saved entities from maps/%s.bsp (%s) to ",
			cl.mapname, GetBspVersionString(cl.worldmodel->bspversion));
		Con_LinkPrintf(full, "^m%s^m", entfilename);
		Con_Printf("\n");
		return;
	}

	// Handle case when map name is provided as argument
	const char* mapname = Cmd_Argv(1);
	char cleaned_mapname[MAX_QPATH];

	COM_StripExtension(mapname, cleaned_mapname, sizeof(cleaned_mapname));

	// Check if this is the currently loaded map
	qboolean matches_current;
	if (FS_IsCaseSensitive())
		matches_current = (cl.worldmodel && !strcmp(cleaned_mapname, cl.mapname));
	else
		matches_current = (cl.worldmodel && !q_strcasecmp(cleaned_mapname, cl.mapname));

	if (matches_current)
	{
		if (!cl.worldmodel->entities)
		{
			Con_SafePrintf("no entities in current map\n");
			return;
		}

		char entfilename[MAX_OSPATH];
		char map_lower[MAX_QPATH];
		char full[MAX_OSPATH];
		q_strlcpy(map_lower, cleaned_mapname, sizeof(map_lower));
		for (char *p = map_lower; *p; ++p)
			*p = q_tolower(*p);
		if (!Entdump_MakeUnique(entfilename, sizeof(entfilename), map_lower)) {
			Con_Printf("could not form unique .ent path\n");
			return;
		}
		q_snprintf(full, sizeof(full), "%s/%s", com_gamedir, entfilename);
		if (!COM_WriteFile(entfilename, cl.worldmodel->entities, strlen(cl.worldmodel->entities)))
		{
			Con_Printf("couldn't save entities to %s\n", entfilename);
			return;
		}
		Con_Printf("saved entities from maps/%s.bsp (%s) to ",
			cleaned_mapname, GetBspVersionString(cl.worldmodel->bspversion));
		Con_LinkPrintf(full, "^m%s^m", entfilename);
		Con_Printf("\n");
		return;
	}

	char bspfilename[MAX_OSPATH];

	// Build full BSP path
	if ((size_t)q_snprintf(bspfilename, sizeof(bspfilename), "maps/%s.bsp", cleaned_mapname) >= sizeof(bspfilename))
	{
		Con_Printf("map name too long\n");
		return;
	}

	// Open and read BSP file
	fshandle_t f;
	unsigned path_id;
	int length = COM_FOpenFile(bspfilename, &f, &path_id);
	if (length <= 0)
	{
		if (FS_IsOpen(&f))
			FS_fclose(&f);
		Con_Printf("couldn't load %s\n", bspfilename);
		return;
	}

	byte* buffer = malloc(length);
	if (!buffer)
	{
		FS_fclose(&f);
		Con_Printf("out of memory for BSP file\n");
		return;
	}

	if (FS_fread(buffer, 1, length, &f) != (size_t)length)
	{
		free(buffer);
		FS_fclose(&f);
		Con_Printf("error reading BSP file\n");
		return;
	}
	FS_fclose(&f);

	dheader_t* header = (dheader_t*)buffer;
	header->version = LittleLong(header->version);

	const char* bspversion = GetBspVersionString(header->version);
	if (!strcmp(bspversion, "Unknown"))
	{
		int version = header->version; // woods
		free(buffer);
		Con_Printf("unsupported BSP version %d\n", version);
		return;
	}

	// Swap header integers to correct endianness
	for (int i = 0; i < HEADER_LUMPS; i++)
	{
		header->lumps[i].fileofs = LittleLong(header->lumps[i].fileofs);
		header->lumps[i].filelen = LittleLong(header->lumps[i].filelen);
	}

	// Get entities lump
	const lump_t* entlump = &header->lumps[LUMP_ENTITIES];
	if (entlump->filelen <= 0)
	{
		free(buffer);
		Con_Printf("no entities in %s\n", bspfilename);
		return;
	}

	// Validate entity lump position
	if (entlump->fileofs < 0 || entlump->fileofs + entlump->filelen >(unsigned int)length)
	{
		free(buffer);
		Con_Printf("invalid entity lump in %s\n", bspfilename);
		return;
	}

	// Point to the entities data in the buffer
	char* entities_data = (char*)(buffer + entlump->fileofs);

	char entfilename[MAX_OSPATH];
	char map_lower[MAX_QPATH];
	char full[MAX_OSPATH];
	q_strlcpy(map_lower, cleaned_mapname, sizeof(map_lower));
	for (char *p = map_lower; *p; ++p)
		*p = q_tolower(*p);
	if (!Entdump_MakeUnique(entfilename, sizeof(entfilename), map_lower)) {
		free(buffer);
		Con_Printf("could not form unique .ent path\n");
		return;
	}
	q_snprintf(full, sizeof(full), "%s/%s", com_gamedir, entfilename);

	// Find the actual length of valid entity text
	size_t text_length = 0;
	while (text_length < entlump->filelen && entities_data[text_length])
		text_length++;

	// Basic validation - check for either '{' or '//' to indicate valid entity data
	qboolean valid_start = false;
	for (size_t i = 0; i < text_length - 1; i++) {
		if (entities_data[i] == '{' || (entities_data[i] == '/' && entities_data[i + 1] == '/')) {
			valid_start = true;
			break;
		}
		// Skip whitespace during validation
		if (entities_data[i] != ' ' && entities_data[i] != '\n' && entities_data[i] != '\r' && entities_data[i] != '\t')
			break;
	}

	if (!valid_start) {
		free(buffer);
		Con_Printf("invalid entity data in %s (no valid entity data found)\n", bspfilename);
		return;
	}

	if (!COM_WriteFile(entfilename, entities_data, text_length))
	{
		free(buffer);
		Con_Printf("couldn't save entities to %s\n", entfilename);
		return;
	}
	Con_Printf("saved entities from %s (%s) to ", bspfilename, bspversion);
	Con_LinkPrintf(full, "^m%s^m", entfilename);
	Con_Printf("\n");

	free(buffer);
}

// The timer an //it message with this entity number and origin refers to.
static struct itemtimer_s *CL_FindItemTimer (int entnum, const vec3_t origin, int *count) // woods #obstimers
{
	struct itemtimer_s *timer;
	int searched = 0;

	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		searched++;
		if (entnum ? timer->entnum == entnum : VectorCompare(timer->origin, origin))
			break;
	}
	if (count)
		*count = searched;
	return timer;
}

/* Puts back what an //it message replaced, when a demo rewinds past it.
 * previous is NULL if the message created the timer. */
void CL_RestoreItemTimer (int entnum, const vec3_t origin, const struct itemtimer_s *previous) // woods #obstimers
{
	struct itemtimer_s *timer = CL_FindItemTimer(entnum, origin, NULL), *next, **link;

	if (!timer)
		return;
	R_ClearItemTimerDecal(timer);
	Z_Free(timer->timername);
	if (!previous)
	{
		for (link = &cl.itemtimers; *link != timer; link = &(*link)->next)
			;
		*link = timer->next;
		Z_Free(timer);
		return;
	}
	next = timer->next;
	*timer = *previous;
	timer->next = next;
	timer->decal = NULL;
	timer->timername = Z_Strdup(previous->timername ? previous->timername : "");
	timer->last_update = cl.time;
	timer->was_paused = false; // the clock jumped, so none of the next step was paused time
}

static void CL_ServerExtension_ItemTimer_f (void) // woods #obstimers (FTE)
{
	// it[cur / ]duration x y z radius 0xRRGGBB "timername" owningent

	if (Cmd_Argc() < 8)
	{
		Con_DPrintf2("Ignoring stufftext: %s\n", Cmd_Argv(0));
		return;
	}

	// Check deathmatch mode
	char buf[4];
	const char* val;
	val = Info_GetKey(cl.serverinfo, "deathmatch", buf, sizeof(buf));
	int deathmatch_mode = val ? atoi(val) : 0;

	float timeout;
	// demo seeks run cl.time a second past the message being read
	double start = (cls.demoplayback && CL_DemoSeekActive()) ? cl.mtime[0] : cl.time;
	const char* e;
	timeout = strtod(Cmd_Argv(1), (char**)&e);
	if (*e == '/') 
	{
		start += timeout;
		timeout = atof(e + 1);
		start -= timeout;
	}

	// Parse remaining arguments
	vec3_t org =
	{
		atof(Cmd_Argv(2)),  // x
		atof(Cmd_Argv(3)),  // y
		atof(Cmd_Argv(4))   // z
	};
	float radius = atof(Cmd_Argv(5));
	const char* tint = Cmd_Argv(6);
	unsigned int rgb = strtoul(tint, NULL, 16);  // Convert tint string to RGB
	const char* timername = (Cmd_Argc() > 7) ? Cmd_Argv(7) : "";
	unsigned long entnum = (Cmd_Argc() > 8) ? strtoul(Cmd_Argv(8), NULL, 0) : 0;
	if (!isfinite(timeout) || !isfinite(start) || timeout < 0 ||
		!isfinite(org[0]) || !isfinite(org[1]) || !isfinite(org[2]) ||
		!isfinite(radius) || radius < 0 || entnum >= (unsigned int)cl.max_edicts)
		return;

	// Skip weapon timers in deathmatch 3
	if (deathmatch_mode == 3 &&
		(strcmp(timername, "lg") == 0 || strcmp(timername, "rl") == 0))
		return;

	// Set defaults if needed
	if (!timeout)
		timeout = FLT_MAX;
	if (!radius)
		radius = 32;

	// Find existing timer or create new one
	struct itemtimer_s* timer;
	int timer_count;
	timer = CL_FindItemTimer(entnum, org, &timer_count);
	if (timer || timer_count < 256)
		CL_AddDemoRewindItemTimer(entnum, org, timer);
	if (!timer)
	{   //didn't find it.
		if (timer_count >= 256)
			return;
		timer = Z_Malloc(sizeof(*timer));
		timer->next = cl.itemtimers;
		cl.itemtimers = timer;
	}

	if ((int)scr_obsitems.value & OBSITEMS_HUD)
	PScript_RunParticleEffectTypeString(org, NULL, 1, "EF_ITEMTIMER");

	// Update timer properties
	if (!VectorCompare(org, timer->origin) || timer->radius != radius)
		R_ClearItemTimerDecal(timer);
	VectorCopy(org, timer->origin);
	timer->start = start;
	timer->duration = timeout;
	timer->radius = radius;
	timer->entnum = entnum;
	timer->last_update = cl.time;
	timer->was_paused = cl.paused || cl.match_pause_time > 0;
	timer->modelindex = 0;
	timer->skinnum = 0;
	timer->model_resolved = false;
	timer->holder = 0;
	timer->holder_peak = 0;
	timer->held_fraction = 0;
	if (entnum > 0 && entnum < (unsigned int)cl.num_entities)
	{
		const entity_t *ent = &cl.entities[entnum];
		/* A pickup message may follow the update that hides its model. */
		timer->modelindex = ent->netstate.modelindex ? ent->netstate.modelindex : ent->baseline.modelindex;
		timer->skinnum = ent->netstate.modelindex ? ent->netstate.skin : ent->baseline.skin;
	}
	timer->end = start + timer->duration;
	timer->rgb[0] = ((rgb >> 16) & 0xff) / 255.0;
	timer->rgb[1] = ((rgb >> 8) & 0xff) / 255.0;
	timer->rgb[2] = ((rgb) & 0xff) / 255.0;

	// Properly handle the timername string
	if (timer->timername)
		Z_Free(timer->timername);
	timer->timername = Z_Strdup(timername);  // Allocate and copy the string
}

static void CL_ServerExtension_Damage_f (void) // woods #damagenumbers
{
	// dmg <slot> <damage> -- crmod, sent to the attacker for each hit
	const char *slotarg, *dmgarg;
	char *end;
	long slot, damage;

	if (Cmd_Argc() < 3)
	{
		Con_DPrintf2("Ignoring stufftext: %s\n", Cmd_Argv(0));
		return;
	}

	// any server can send this: accept only plain integers in range
	slotarg = Cmd_Argv(1);
	dmgarg = Cmd_Argv(2);
	slot = strtol(slotarg, &end, 10);
	if (end == slotarg || *end)
		return;
	damage = strtol(dmgarg, &end, 10);
	if (end == dmgarg || *end)
		return;
	if (slot < 0 || slot >= cl.maxclients || damage <= 0)
		return;

	SCR_AddDamageNumber ((int)slot, (int)q_min(damage, 9999L));
}

static void CL_ServerExtension_TeamInfo_f(void) // woods #teaminfo
{
	int pidx = atoi(Cmd_Argv(1));
	vec3_t org = {
		atof(Cmd_Argv(2)),
		atof(Cmd_Argv(3)),
		atof(Cmd_Argv(4))
	};
	float health = atof(Cmd_Argv(5));
	float armor = atof(Cmd_Argv(6));
	unsigned int items = strtoul(Cmd_Argv(7), NULL, 0);
	float speed = atof(Cmd_Argv(8));

	if (pidx >= 0 && pidx < cl.maxclients)
	{
		scoreboard_t* player = &cl.scores[pidx];
		CL_AddDemoRewindTeamInfo(pidx);
		player->tinfo.time = cl.time + 5;
		player->tinfo.health = health;
		player->tinfo.armor = armor;
		player->tinfo.items = items;
		player->tinfo.speed = speed;
		VectorCopy(org, player->tinfo.origin);
	}
}

static void CL_ServerExtension_FullServerinfo_f(void)
{
	const char *newserverinfo = Cmd_Argv(1);
	Q_strncpy(cl.serverinfo, newserverinfo, sizeof(cl.serverinfo));	//just replace it

	CL_UpdatePlaymodeFromServerinfo ();
	PMCL_ServerinfoUpdated();
	PR_CSQC_ServerInfoChanged();
}
static void CL_ServerExtension_ServerinfoUpdate_f(void)
{
	const char *newserverkey = Cmd_Argv(1);
	const char *newservervalue = Cmd_Argv(2);
	CL_AddDemoRewindFlag(newserverkey); // woods #flagstatus
	Info_SetKey(cl.serverinfo, sizeof(cl.serverinfo), newserverkey, newservervalue);

	CL_UpdatePlaymodeFromServerinfo ();
	PMCL_ServerinfoUpdated();
	PR_CSQC_ServerInfoChanged();
}

// Puts back what an //svi message for a CTF flag replaced, when a demo rewinds past it.
void CL_RestoreFlagState(const char *key, const char *value) // woods #flagstatus
{
	Info_SetKey(cl.serverinfo, sizeof(cl.serverinfo), key, value);
	PR_CSQC_ServerInfoChanged();
}

int	Sbar_ColorForMap (int m);
byte *CL_PLColours_ToRGB(plcolour_t *c)
{
	if (c->type == 2)
		return c->rgb;
	else if (c->type == 1)
		return (byte *)(d_8to24table + (c->basic<<4)+8);
	else
		return (byte*)&d_8to24table[15];
}
char *CL_PLColours_ToString(plcolour_t c)
{
	if (c.type == 2)
		return va("0x%02x%02x%02x", c.rgb[0], c.rgb[1], c.rgb[2]);
	else if (c.type == 1)
		return va("%i", c.basic);
	return "0";
}

plcolour_t CL_PLColours_FromLegacy(int val)
{
	plcolour_t c;
	val&=0xf;
	c.type = 1;
	c.basic = val;
	c.rgb[0] = c.rgb[1] = c.rgb[2] = val; //fixme... store proper palette?

	return c;
}

plcolour_t CL_PLColours_Parse(const char *s)
{
	plcolour_t c;
	unsigned int v = strtoul(s, NULL, 0);
	if (!strncmp(s, "0x", 2))
	{
		c.type = 2;
		c.basic = 0;	//find nearest?
		c.rgb[0] = 0xff&(v>>16);
		c.rgb[1] = 0xff&(v>>8);
		c.rgb[2] = 0xff&(v>>0);
	}
	else if (*s)
		return CL_PLColours_FromLegacy(v);
	else
	{
		c.type = 0;
		c.basic = 0;
		c.rgb[0] = c.rgb[1] = c.rgb[2] = 0xff;
	}
	return c;
}
static void CL_UserinfoChanged(scoreboard_t *sb)
{
	char tmp[64];
	Info_GetKey(sb->userinfo, "name", sb->name, sizeof(sb->name));
	CL_Translate_PlayerChanged((int)(sb - cl.scores), sb->name);
	Info_GetKey(sb->userinfo, "topcolor", tmp, sizeof(tmp));
	sb->shirt = CL_PLColours_Parse(*tmp?tmp:"0");
	Info_GetKey(sb->userinfo, "bottomcolor", tmp, sizeof(tmp));
	sb->pants = CL_PLColours_Parse(*tmp?tmp:"0");

	//for qw compat. remember that keys with an asterisk are blocked from setinfo (still changable via ssqc though).
	sb->spectator = atoi(Info_GetKey(sb->userinfo, "*spectator", tmp, sizeof(tmp)));	//0=regular player, 1=spectator, 2=spec-with-scores aka waiting their turn to (re)spawn.
	//Info_GetKey(sb->userinfo, "team", sb->team, sizeof(sb->team));
	//Info_GetKey(sb->userinfo, "skin", sb->skin, sizeof(sb->skin));

	if (sb - cl.scores == cl.realviewentity - 1)
		CL_UpdateEyecam ();
}
static void CL_ServerExtension_FullUserinfo_f(void)
{
	size_t slot = atoi(Cmd_Argv(1));
	const char *newserverinfo = Cmd_Argv(2);
	if (slot < cl.maxclients)
	{
		scoreboard_t *sb = &cl.scores[slot];
		Q_strncpy(sb->userinfo, newserverinfo, sizeof(sb->userinfo));	//just replace it
		CL_UserinfoChanged(sb);
		PR_CSQC_PlayerInfoChanged((int)slot);
	}
}
static void CL_ServerExtension_UserinfoUpdate_f(void)
{
	size_t slot = atoi(Cmd_Argv(1));
	const char *newserverkey = Cmd_Argv(2);
	const char *newservervalue = Cmd_Argv(3);
	if (slot < cl.maxclients)
	{
		scoreboard_t *sb = &cl.scores[slot];
		Info_SetKey(sb->userinfo, sizeof(sb->userinfo), newserverkey, newservervalue);
		CL_UserinfoChanged(sb);
		PR_CSQC_PlayerInfoChanged((int)slot);
	}
}
static void SV_DecodeUserInfo(client_t *client)
{
	char tmp[64];
	int top, bot;

	//figure out the player's colours
	Info_GetKey(client->userinfo, "topcolor", tmp, sizeof(tmp));
	top = atoi(tmp)&15;
	if (top > 13)
		top = 13;
	Info_GetKey(client->userinfo, "bottomcolor", tmp, sizeof(tmp));
	bot = atoi(tmp)&15;
	if (bot > 13)
		bot = 13;
	//update their entity
	client->edict->v.team = bot+1;
	client->colors = (top<<4) | bot;

	//pick out a name and try to clean it up a little.
	Info_GetKey(client->userinfo, "name", tmp, sizeof(tmp));
	if (!*tmp)
		q_strlcpy(tmp, "unnamed", sizeof(tmp));

	if (Q_strcmp(client->name, tmp) != 0)
	{	//name changed.
		// Save preferred name before duplicate check modifies it
		q_strlcpy(client->desired_name, tmp, sizeof(client->desired_name));

		if (client->name[0] && strcmp(client->name, "unconnected") )
			Con_Printf ("%s renamed to %s\n", client->name, tmp);
		q_strlcpy (client->name, tmp, sizeof(client->name));
		client->edict->v.netname = PR_SetEngineString(client->name);
		PR_InvalidateFindEntvar (qcvm, netname);
		SV_CheckDuplicateNames(client); // woods #dupnames
	}
}
void SV_SanitizeNameChars(char *name)
{
	// Preserve Quake glyphs while keeping names on one console line.
	for (; *name; name++)
	{
		if (*name == '\n')
			*name = ' ';
		else if (*name == '\r')
			*name = (char)141;
	}
}

void SV_UpdateInfo(int edict, const char *keyname, const char *value)
{
	char oldvalue[1024];
	char sanitized_name[sizeof(svs.clients[0].userinfo)];

	char *info;
	size_t infosize;
	const char *pre;
	client_t *cl;
	client_t *infoplayer = NULL;
	char prestr[64];

	if (!edict)
	{
		cvar_t *var = Cvar_FindVar(keyname);
		if (var && var->flags & CVAR_SERVERINFO)
		{
			Cvar_Set(var->name, value);
			return;
		}
		info = svs.serverinfo;
		infosize = sizeof(svs.serverinfo);
		pre = "//svi";
	}
	else if (edict <= svs.maxclients)
	{
		edict-=1;
		infoplayer = &svs.clients[edict];
		info = infoplayer->userinfo;
		infosize = sizeof(infoplayer->userinfo);
		q_snprintf(prestr, sizeof(prestr), "//ui %i", edict);
		pre = prestr;
	}
	else
		return;

	// Normalize before comparison, storage and broadcast. Leave oversized
	// values to Info_SetKey's existing rejection instead of truncating them.
	if (infoplayer && !strcmp(keyname, "name") && strlen(value) < sizeof(sanitized_name))
	{
		q_strlcpy(sanitized_name, value, sizeof(sanitized_name));
		SV_SanitizeNameChars(sanitized_name);
		value = sanitized_name;
	}

	Info_GetKey(info, keyname, oldvalue, sizeof(oldvalue));
	if (strcmp(value, oldvalue))
	{	//its changed. actually broadcast it.
		Info_SetKey(info, infosize, keyname, value);
		if (infoplayer)
		{
			SV_DecodeUserInfo(infoplayer);

			if (!strcmp(keyname, "name") && infoplayer->name[0]) // woods #dupnames
			{
				SV_CheckDuplicateNames(infoplayer);
				SV_ReapplyPreferredNames(infoplayer);
			}

			if (sv_mapcrc.value && !strcmp(keyname, "*mapmismatch") && !strcmp(value, "1")) // woods #mapcrc
			{
				// Notify all players about the map mismatch
				client_t *notify_cl;
				for (notify_cl = svs.clients; notify_cl < svs.clients+svs.maxclients; notify_cl++)
				{
					if (notify_cl->active && notify_cl != infoplayer)
					{
						MSG_WriteByte(&notify_cl->message, svc_print);
						MSG_WriteString(&notify_cl->message, va("^3%s connected with a different map version\n", infoplayer->name));
					}
				}
				Con_Printf("^3%s connected with a different map version\n", infoplayer->name);
			}
		}

		if (*keyname == '_' || !sv.active)
			return;	//underscore means private (user) keys. these are not networked to clients.

		Info_GetKey(info, keyname, oldvalue, sizeof(oldvalue));
		value = oldvalue;

		for (cl = svs.clients; cl < svs.clients+svs.maxclients; cl++)
		{
			if (cl->active)
			{
				if (cl->protocol_pext2 & PEXT2_PREDINFO)
				{
					MSG_WriteByte (&cl->message, svc_stufftext);
					MSG_WriteString (&cl->message, va("%s \"%s\" \"%s\"\n", pre, keyname, value));
				}
				else if (infoplayer && !strcmp(keyname, "name"))
				{
					MSG_WriteByte (&cl->message, svc_updatename);
					MSG_WriteByte (&cl->message, edict);
					MSG_WriteString (&cl->message, value);
				}
				else if (infoplayer && (!strcmp(keyname, "topcolor") || !strcmp(keyname, "bottomcolor")))
				{
					MSG_WriteByte (&cl->message, svc_updatecolors);
					MSG_WriteByte (&cl->message, edict);
					MSG_WriteByte (&cl->message, infoplayer->colors);
				}
			}
		}
	}
}
static void CL_ServerExtension_Ignore_f(void)
{
	Con_DPrintf2("Ignoring stufftext: %s\n", Cmd_Argv(0));
}

void CL_ClearScoreboardPacketLoss(void)
{
	int i;

	if (!cl.scores || cl.maxclients <= 0)
		return;

	for (i = 0; i < cl.maxclients && i < MAX_SCOREBOARD; i++)
	{
		cl.scores[i].packetloss = 0;
		cl.scores[i].movementloss = 0;
	}
}

static void CL_PingPLReport_Parse(int startslot, int firstarg)
{
	int arg;
	int slot;
	int argc;

	if (!cl.scores || cl.maxclients <= 0 || startslot < 0)
		return;

	argc = Cmd_Argc();
	slot = startslot;
	for (arg = firstarg; arg + 1 < argc && slot < cl.maxclients && slot < MAX_SCOREBOARD; arg += 2, slot++)
	{
		char *end;
		int ping = atoi(Cmd_Argv(arg));
		int packetloss = (int)strtol(Cmd_Argv(arg + 1), &end, 0);
		int movementloss = 0;

		if (end && *end == ',')
			movementloss = atoi(end + 1);

		cl.scores[slot].ping = CLAMP(0, ping, 9999);
		cl.scores[slot].packetloss = CLAMP(0, packetloss, 100);
		cl.scores[slot].movementloss = CLAMP(0, movementloss, 100);
		CL_TargetPing_NoteServerPing (slot, cl.scores[slot].ping);
		if (netdiag_active) // woods #netgraph -- movement loss only when the report carried it
			NetDiag_Ping (slot, cl.scores[slot].ping, (end && *end == ',') ? cl.scores[slot].movementloss : -1);
	}

	cl.pingplreport_received = true;
	cl.pings_requested = 0;
	cl.pings_unsupported = false;
}

static void CL_PingPLReport_f(void)
{
	CL_PingPLReport_Parse(0, 1);
}

static void CL_PingPLReport2_f(void)
{
	int startslot;

	if (Cmd_Argc() < 2)
		return;

	startslot = atoi(Cmd_Argv(1));
	CL_PingPLReport_Parse(startslot, 2);
}

static void CL_LegacyColor_f(void)
{	//spike -- code to handle the legacy _cl_color cvar (we now use separate qw-style topcolor/bottomcolor userinfo cvars)
	int col = atoi(Cmd_Argv(1));
	Cvar_SetValue("topcolor",		(col>>4)&0xf);
	Cvar_SetValue("bottomcolor",	(col>>0)&0xf);
}

/*
===============
CL_Onload_Completion_f -- woods #onload
===============
*/
static void CL_Onload_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("\"\"", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("bookmarks", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("browser", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("connect", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("console", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("demo", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("exec", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("history", partial, NULL, NULL); // #demolistsort add arg
	Con_AddToTabList("save", partial, NULL, NULL); // #demolistsort add arg

	return;
}

/*
===============
CL_ContentFilter_Completion_f -- woods #iwtabcomplete
===============
*/
static void CL_ContentFilter_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "partial", NULL);
	Con_AddToTabList("2", partial, "full", NULL);
}

/*
===============
CL_ChatMode_Completion_f
===============
*/
static void CL_ChatMode_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off; use say for chat", NULL);
	Con_AddToTabList("1", partial, "unknown console input becomes chat", NULL);
	Con_AddToTabList("2", partial, "chat-first; remove space for commands", NULL);
	Con_AddToTabList("3", partial, "leading space chats; unspaced is command", NULL);
}

/*
===============
CL_Autovote_List_Completion_f -- woods #autovote
===============
*/
static void CL_Autovote_List_Completion_f(cvar_t* cvar, const char* partial)
{
	static const struct
	{
		const char* value;
		const char* type;
	} options[] =
	{
		{ "player", "name" },
		{ "powerzord", "name" },
		{ "sofdm3", "map" },
		{ "change level", "vote" },
		{ "next level", "vote" },
		{ "change map", "vote" },
		{ "change gametype", "vote" },
		{ "change mode", "vote" },
		{ "change frag limit", "vote" },
		{ "frag limit", "vote" },
		{ "change match length", "vote" },
		{ "match length", "vote" },
		{ "change overtime", "vote" },
		{ "overtime", "vote" },
		{ "weaponstay", "vote" },
		{ "grappling hook", "vote" },
		{ "entity set", "vote" },
		{ "alternative entity set", "vote" },
		{ "standard entity set", "vote" },
		{ "gibs", "vote" },
		{ "quad", "vote" },
		{ "pentagram", "vote" },
		{ "ring of shadows", "vote" },
		{ "obituaries", "vote" },
		{ "match autopause", "vote" },
		{ "prediction", "vote" },
		{ "runes", "vote" },
		{ "abort match", "vote" },
		{ "powerup dropping", "vote" },
		{ "pause the match", "vote" },
		{ "unpause the match", "vote" },
		{ "lock the match", "vote" },
		{ "allow new players to join", "vote" },
		{ "start the timer", "vote" },
		{ "randomly reshuffle the teams", "vote" },
		{ "qwsucks", "vote" },
		{ "q14ever", "vote" },
		{ "free for all", "gametype" },
		{ "team deathmatch", "gametype" },
		{ "deathmatch", "gametype" },
		{ "ctf", "mode" },
		{ "capture the flag", "gametype" },
		{ "clan arena", "gametype" },
		{ "rocket arena", "gametype" },
		{ "dm", "mode" },
		{ "duel", "gametype" },
		{ "airshot", "gametype" },
		{ "wipeout", "gametype" },
		{ "ctf duel", "gametype" },
		{ "timelimit", "vote" },
		{ "normal", "mode" },
		{ "practice", "mode" },
		{ "match", "mode" }
	};
	char candidate[MAXCMDLINE];
	const char* comma = strrchr(partial, ',');
	const char* semicolon = strrchr(partial, ';');
	const char* separator = comma;
	size_t prefix_len = 0;
	size_t i;

	if (Cmd_Argc() != 2)
		return;

	if (!separator || (semicolon && semicolon > separator))
		separator = semicolon;

	if (separator)
	{
		prefix_len = (size_t)((separator + 1) - partial);
		while (partial[prefix_len] && q_isspace((unsigned char)partial[prefix_len]))
			prefix_len++;
	}

	// offer mode keywords at first position
	if (!prefix_len)
	{
		Con_AddToTabList("exclude", partial, "mode", NULL);
		Con_AddToTabList("include", partial, "mode", NULL);
	}

	for (i = 0; i < sizeof(options) / sizeof(options[0]); ++i)
	{
		if (prefix_len)
			q_snprintf(candidate, sizeof(candidate), "%.*s%s", (int)prefix_len, partial, options[i].value);
		else
			q_strlcpy(candidate, options[i].value, sizeof(candidate));

		Con_AddToTabList(candidate, partial, options[i].type, NULL);
	}
}

/*
===============
CL_DemoFormat_Completion_f
===============
*/
static void CL_DemoFormat_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	if (Cmd_Argc() != 2)
		return;

	Con_AddToTabList("dem", partial, "raw demo", NULL);
#ifdef USE_ZLIB
	Con_AddToTabList("dz", partial, "dzip archive", NULL);
#endif
}

/*
===============
CL_DemoMinFrames_Completion_f
===============
*/
static void CL_DemoMinFrames_Completion_f(cvar_t* cvar, const char* partial)
{
	static const struct
	{
		const char* value;
		const char* type;
	} thresholds[] =
	{
		{ "0",     "off" },
		{ "72",    "hide <1s" },
		{ "720",   "hide <10s" },
		{ "2160",  "hide <30s" },
		{ "4320",  "hide <1min" },
		{ "-72",   "delete <1s" },
		{ "-720",  "delete <10s" },
		{ "-2160", "delete <30s" },
		{ "-4320", "delete <1min" },
	};
	size_t i;

	(void)cvar;

	if (Cmd_Argc() != 2)
		return;

	for (i = 0; i < Q_COUNTOF(thresholds); i++)
		Con_AddToTabList(thresholds[i].value, partial, thresholds[i].type, NULL);
}

/*
===============
CL_PlayerColor_Completion_f -- woods #iwtabcomplete
===============
*/
static void CL_PlayerColor_Completion_f(cvar_t* cvar, const char* partial)
{
	static const struct
	{
		const char* value;
		const char* type;
	} colors[] =
	{
		{ "0", "white" },
		{ "1", "brown" },
		{ "2", "light blue" },
		{ "3", "green" },
		{ "4", "red" },
		{ "5", "orange" },
		{ "6", "gold" },
		{ "7", "peach" },
		{ "8", "purple" },
		{ "9", "magenta" },
		{ "10", "tan" },
		{ "11", "green" },
		{ "12", "yellow" },
		{ "13", "blue" },
		{ "0x66ff00", "bright green" },
		{ "0xff00cd", "bright magenta" },
		{ "0xffff00", "bright yellow" }
	};
	size_t i;

	(void)cvar;

	if (Cmd_Argc() != 2)
		return;

	for (i = 0; i < sizeof(colors) / sizeof(colors[0]); i++)
		Con_AddToTabList(colors[i].value, partial, colors[i].type, NULL);
}

/*
===============
CL_Name_Completion_f -- woods #namehistory

uses the shared name tab-complete helpers in console.c so the user can type
the ascii equivalent of a name that contains quake special chars
===============
*/
static void CL_Name_Completion_f (cvar_t *cvar, const char *partial)
{
	filelist_item_t *item;
	char unfun_partial[32];
	const char *match_partial;

	(void)cvar;

	if (Cmd_Argc() != 2)
		return;

	NameHistory_Init();

	match_partial = Con_DequakePartial (partial, unfun_partial, sizeof(unfun_partial));

	for (item = namehistorylist; item; item = item->next)
		Con_AddNameToTabList (item->name, partial, match_partial);
}

/* cl_status: our gamedir, plus the server's when it differs (that skips downloads, csprogs.dat included) */
static void CL_StatusGamedir (void)
{
	Con_Printf ("gamedir          : %s\n", COM_GetGameNames (true));
	if (cl.wronggamedir && *cl.server_gamedir)
		Con_Printf ("server gamedir   : %s (differs)\n", cl.server_gamedir);
}

/*
==============
CL_Status_f

FTE-named connection status (FTE: engine/client/cl_main.c CL_Status_f).
Only the parts QSS-M tracks; the csqc section explains what happened to
the server's module, separating the download result from the load state.
==============
*/
static void CL_Status_f (void)
{
	char		buf[64];
	const char	*addr;
	const char	*hash, *size;
	const char	*proto;

	if (cls.state != ca_connected)
	{
		Con_Printf ("not connected\n");
		return;
	}

	addr = cls.demoplayback ? "demo playback" : (cls.netcon ? NET_QSocketGetTrueAddressString (cls.netcon) : NULL);
	Con_Printf ("server address   : %s\n", (addr && *addr) ? addr : (sv.active ? "local" : "unknown"));
	switch (cl.protocol)
	{
	case PROTOCOL_NETQUAKE:
		proto = (cls.netcon && NET_QSocketGetProQuakeAngleHack (cls.netcon)) ? "ProQuake" : "NetQuake";
		break;
	case PROTOCOL_FITZQUAKE:		proto = "FitzQuake";	break;
	case PROTOCOL_RMQ:				proto = "RMQ";			break;
	case PROTOCOL_VERSION_BJP3:		proto = "BJP3";			break;
	case PROTOCOL_VERSION_DP7:		proto = "DPP7";			break;
	default:						proto = "Unknown";		break;
	}
	Con_Printf ("network protocol : %s (%i)%s\n", proto, cl.protocol, (cl.protocol_pext1 || cl.protocol_pext2) ? " + FTE extensions" : "");
	// just the more interesting extensions, as FTE does
	if (cl.protocol_pext1 & PEXT1_CSQC)
		Con_Printf ("\tcsqc info\n");
	if (cl.protocol_pext1 & PEXT1_CHUNKEDDOWNLOADS)
		Con_Printf ("\tchunked downloads\n");
	if (cl.protocol_pext2 & PEXT2_VOICECHAT)
		Con_Printf ("\tvoice chat\n");
	if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		Con_Printf ("\treplacement deltas\n");
	if (cl.protocol_pext2 & PEXT2_PREDINFO)
		Con_Printf ("\tinput acks\n");
	if (cl.protocol_pext2 & PEXT2_INFOBLOBS)
		Con_Printf ("\tinfoblobs\n");
	// FTE only says "extended coords"; name the encoding, since 999 alone doesn't say which one the server chose
	if (cl.protocolflags & PRFL_FLOATCOORD)
		Con_Printf ("coordinates      : 32-bit float\n");
	else if (cl.protocolflags & PRFL_INT32COORD)
		Con_Printf ("coordinates      : 32-bit fixed\n");
	else if (cl.protocolflags & PRFL_24BITCOORD)
		Con_Printf ("coordinates      : 24-bit fixed\n");
	else
		Con_Printf ("coordinates      : 16-bit fixed\n");

	if (cl.worldmodel)
	{
		char	mapname[MAX_QPATH];
		int		secs = (int)q_max (cl.time, 0.0);
		if (secs >= 3600)
			Con_Printf ("map uptime       : %i:%02i:%02i\n", secs / 3600, (secs / 60) % 60, secs % 60);
		else
			Con_Printf ("map uptime       : %i:%02i\n", secs / 60, secs % 60);
		COM_FileBase (cl.worldmodel->name, mapname, sizeof (mapname));
		Con_Printf ("current map      : %s (%s)\n", mapname, cl.levelname);
	}

	if (cl_csqcstatus.loaded && cl.qcvm.progs)
		Con_Printf ("csqc             : loaded, %s\n", cl_csqcstatus.state);
	else
		Con_Printf ("csqc             : %s\n", *cl_csqcstatus.state ? cl_csqcstatus.state : "not loaded yet");

	hash = Info_GetKey (cl.serverinfo, "*csprogs", buf, sizeof (buf));
	if (*hash)
	{
		char sizebuf[32];
		q_strlcpy (sizebuf, hash, sizeof (sizebuf));	// Info_GetKey reuses buf
		size = Info_GetKey (cl.serverinfo, "*csprogssize", buf, sizeof (buf));
		if (*size)
			Con_Printf ("csqc server      : %08x, %lu bytes\n", (unsigned int)strtoul (sizebuf, NULL, 0), strtoul (size, NULL, 0));
		else
			Con_Printf ("csqc server      : %08x\n", (unsigned int)strtoul (sizebuf, NULL, 0));
	}
	if (*cl_csqcstatus.download)
		Con_Printf ("csqc download    : %s\n", cl_csqcstatus.download);

	if (!cl_csqcstatus.loaded || !cl.qcvm.progs)
	{
		CL_StatusGamedir ();
		return;
	}

	Con_Printf ("csqc file        : %s (%u KB, %08x)\n", cl_csqcstatus.file, (cl_csqcstatus.size + 1023) / 1024, cl_csqcstatus.hash);
	Con_Printf ("csqc entry points:%s%s%s%s\n",
		cl.qcvm.extfuncs.CSQC_UpdateView ? " CSQC_UpdateView" : "",
		cl.qcvm.extfuncs.CSQC_DrawHud ? " CSQC_DrawHud" : "",
		cl.qcvm.extfuncs.CSQC_DrawScores ? " CSQC_DrawScores" : "",
		(cl.qcvm.extfuncs.CSQC_UpdateView || cl.qcvm.extfuncs.CSQC_DrawHud || cl.qcvm.extfuncs.CSQC_DrawScores) ? "" : " none");
	if (!cl.qcvm.extfuncs.CSQC_UpdateView)
		Con_Printf ("engine hud       : %s\n", cl.qcvm.extfuncs.CSQC_DrawHud ? "partial (sbar drawn by CSQC_DrawHud)" : "on");
	else
		Con_Printf ("engine hud       : %s\n", PR_CSQC_EngineHudRequested () ? "on (requested by csqc)" : "off (owned by csqc)");

	if (cl.qcvm.edicts)
	{
		int i, active = 0;
		for (i = 0; i < cl.qcvm.num_edicts; i++)
		{
			edict_t *ed = (edict_t *)((byte *)cl.qcvm.edicts + i * cl.qcvm.edict_size);
			// same rule as ED_Alloc: a recently freed entity can't be reused yet
			if (ed->free && (ed->freetime < 2 || cl.qcvm.time - ed->freetime > 0.5))
				continue;
			active++;
		}
		Con_Printf ("csqc entities    : %i/%i/%i (strings: %i)\n", active, cl.qcvm.num_edicts, cl.qcvm.max_edicts,
			cl.qcvm.numknownstrings);	// the string table grows, so there's no max to show
	}
	{
		int count;
		for (count = 1; count < MAX_MODELS; count++)
			if (!*cl.model_name_csqc[count])
				break;
		Con_Printf ("csqc models      : %i/%i\n", count, MAX_MODELS);
		Con_Printf ("client sounds    : %i\n", S_NumKnownSfx ());
#ifdef PSET_SCRIPT
		for (count = 1; count < MAX_PARTICLETYPES; count++)
			if (!cl.local_particle_precache[count].name)
				break;
		if (count != 1)
			Con_Printf ("csqc particles   : %i/%i\n", count, MAX_PARTICLETYPES);
#endif
	}
	CL_StatusGamedir ();
}

static void CL_ServerExtension_Water_f (void)
{
	const char *value = Cmd_Argv (1);

	if (Cmd_Argc () == 2 && (value[0] == '0' || value[0] == '1') && !value[1])
		cl.forceunderwater = value[0] == '1';
}

/*
=================
CL_Init
=================
*/
void CL_Init (void)
{
	SZ_Alloc (&cls.message, 1024);
	cls.download.percent = -1.0f;
	CL_Demo_Init();
	CL_Translate_Init();
	Mapshot_Init();			// before Discord: presence and alerts resolve mapshot URLs
	Discord_Init();

	CL_InitInput ();
	CL_InitTEnts ();

	Cvar_RegisterVariable (&cl_name);
	Cvar_RegisterAlias    (&cl_name, "_cl_name");	//spike -- for compat with configs now that 'name' is a cvar in its own right.
	Cvar_SetCompletion (&cl_name, &CL_Name_Completion_f); // woods #namehistory
	Cvar_RegisterVariable (&cl_topcolor);
	Cvar_RegisterVariable (&cl_bottomcolor);
	Cvar_SetCompletion (&cl_topcolor, &CL_PlayerColor_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&cl_bottomcolor, &CL_PlayerColor_Completion_f); // woods #iwtabcomplete
	Cmd_AddCommand ("_cl_color", CL_LegacyColor_f);	//for loading vanilla configs (we have separate qw-style topcolor/bottomcolor userinfo cvars instead)
	Cvar_RegisterVariable (&cl_upspeed);
	Cvar_RegisterVariable (&cl_forwardspeed);
	Cvar_RegisterVariable (&cl_backspeed);
	Cvar_RegisterVariable (&cl_sidespeed);
	Cvar_RegisterVariable (&cl_noclip_speed);
	Cvar_RegisterVariable (&cl_movespeedkey);
	Cvar_RegisterVariable (&cl_yawspeed);
	Cvar_RegisterVariable (&cl_pitchspeed);
	Cvar_RegisterVariable (&cl_anglespeedkey);
	Cvar_RegisterVariable (&cl_shownet);
	NetDiag_Init (); // woods #netgraph
	Cvar_RegisterVariable (&cl_nolerp);
	Cvar_RegisterVariable (&cl_smoothcam_cubic); // woods #smoothcam
	Cvar_RegisterVariable (&cl_nopred);
	Cvar_RegisterVariable (&lookspring);
	Cvar_RegisterVariable (&lookstrafe);
	Cvar_RegisterVariable (&sensitivity);
	
	Cvar_RegisterVariable (&cl_alwaysrun);

	Cvar_RegisterVariable (&m_pitch);
	Cvar_RegisterVariable (&m_yaw);
	Cvar_RegisterVariable (&m_forward);
	Cvar_RegisterVariable (&m_side);

	Cvar_RegisterVariable (&cfg_unbindall);
	Cvar_RegisterVariable (&cfg_save_aliases); // woods #serveralias

	Cvar_RegisterVariable (&cl_maxpitch); //johnfitz -- variable pitch clamping
	Cvar_RegisterVariable (&cl_minpitch); //johnfitz -- variable pitch clamping
	Cvar_RegisterVariable (&cl_maxroll);
	Cvar_RegisterVariable (&cl_recordingdemo); //spike -- for mod hacks. combine with cvar_string or something
	Cvar_RegisterVariable (&cl_demo_format);
	Cvar_SetCompletion (&cl_demo_format, &CL_DemoFormat_Completion_f);
	Cvar_RegisterVariable (&cl_demo_minframes);
	Cvar_SetCompletion (&cl_demo_minframes, &CL_DemoMinFrames_Completion_f);
	Cvar_RegisterVariable (&cl_demoreel);
	Cvar_RegisterVariable (&cl_confirmquit);
	Cvar_RegisterVariable (&cl_demoreel_playback_controls);

	Cvar_RegisterVariable (&cl_beams_polygons); // woods #beamspoly
	Cvar_RegisterVariable (&cl_truelightning); // woods for #truelight
	Cvar_RegisterVariable (&cl_lightning_zadjust); // woods for #truelight
	Cvar_RegisterVariable (&gl_lightning_alpha); // woods for lighting alpha #lightalpha
	Cvar_RegisterVariable (&cl_chatmode); // woods for #ezsay
	Cvar_RegisterVariable (&cl_announce_transfer);
	Cvar_SetCompletion (&cl_chatmode, &CL_ChatMode_Completion_f);
	Cvar_RegisterVariable (&cl_afk); // woods #smartafk
	Cvar_RegisterVariable (&cl_idle); // woods #smartafk
	Cvar_RegisterVariable (&cl_idledisconnect); // #idledisconnect
	Cvar_RegisterVariable (&r_rocketlight); // woods #rocketlight
	Cvar_RegisterVariable (&r_explosionlight); // woods #explosionlight
	Cvar_RegisterVariable (&cl_muzzleflash); // woods #muzzleflash
	Cvar_RegisterVariable (&cl_deadbodyfilter); // woods #deadbody
	Cvar_RegisterVariable (&cl_r2g); // woods #r2g
	Cvar_RegisterVariable (&cl_demoeyes); // woods #demoeyes
	Cvar_RegisterVariable (&cl_ctf_pub_modelswap); // woods #ctfpubmodels

	Cvar_RegisterVariable (&w_switch); // woods #autoweapon
	Cvar_RegisterVariable (&b_switch); // woods #autoweapon
	Cvar_RegisterVariable (&f_status); // woods #flagstatus

	Cvar_RegisterVariable (&cl_ambient); // woods #stopsound
	Cvar_RegisterVariable (&cl_smartspawn); // woods #spawntrainer
	Cvar_RegisterVariable (&r_coloredpowerupglow); // woods
	Cvar_RegisterVariable (&r_poweruplightflicker);
	Cvar_RegisterVariable (&cl_bobbing); // woods (joequake #weaponbob)

    CL_InitWebDownloads(false);

	Cvar_RegisterVariable (&cl_autovote); // woods #autovote
	Cvar_RegisterVariable (&cl_autovote_list); // woods #autovote
	Cvar_SetCompletion (&cl_autovote_list, &CL_Autovote_List_Completion_f); // woods #autovote
	Cvar_RegisterVariable (&cl_onload); // woods #onload
	Cvar_SetCompletion (&cl_onload, &CL_Onload_Completion_f); // woods #onload
	Cvar_RegisterVariable (&cl_contentfilter); // woods #contentfilter
	Cvar_SetCompletion (&cl_contentfilter, &CL_ContentFilter_Completion_f); // woods #iwtabcomplete

	Cvar_RegisterVariable(&cl_rot); // woods #clmrotate
	Cvar_SetCallback(&cl_rot, CL_RotateModel_OnChange); // woods #clmrotate
	Cvar_SetCompletion(&cl_rot, CL_RotateModel_Cvar_Completion_f); // woods #clmrotate
	CL_RotateModel_RebuildFromCvar(); // woods #clmrotate
    CL_InitWebDownloads(true);

	Cmd_AddCommand ("entities", CL_PrintEntities_f);
	Cmd_AddCommand ("disconnect", CL_Disconnect_f);
	Cmd_AddCommand ("record", CL_Record_f);
	Cmd_AddCommand ("markdemo", CL_DemoMark_f);
	Cmd_AddCommand ("stop", CL_Stop_f);
	Cmd_AddCommand ("playdemo", CL_PlayDemo_f);
	Cmd_AddCommand ("timedemo", CL_TimeDemo_f);
	Cmd_AddCommand ("jumpdemo", CL_JumpDemo_f);

	Cmd_AddCommand ("tracepos", CL_Tracepos_f); //johnfitz
	Cmd_AddCommand ("cl_status", CL_Status_f);
	Cmd_AddCommand ("cl_lowlatency_status", CL_LowLatencyStatus_f);
	Cmd_AddCommand ("viewpos", CL_Viewpos_f); //johnfitz

	Cmd_AddCommand("entdump", &CL_Entdump_f); // woods #entcopy
	Cmd_AddCommand("rotatemodel", CL_RotateModel_f); // woods #clmrotate

	//spike -- serverinfo stuff
	Cmd_AddCommand_ServerCommand ("fullserverinfo", CL_ServerExtension_FullServerinfo_f);
	Cmd_AddCommand_ServerCommand ("svi", CL_ServerExtension_ServerinfoUpdate_f);

	//spike -- userinfo stuff
	Cmd_AddCommand_ServerCommand ("fui", CL_ServerExtension_FullUserinfo_f);
	Cmd_AddCommand_ServerCommand ("ui", CL_ServerExtension_UserinfoUpdate_f);

	Cmd_AddCommand_ServerCommand ("v_water", CL_ServerExtension_Water_f);

	//spike -- add stubs to mute various invalid stuffcmds
	Cmd_AddCommand_ServerCommand ("paknames", CL_ServerExtension_Ignore_f); //package names in use by the server (including gamedir+extension)
	Cmd_AddCommand_ServerCommand ("paks", CL_ServerExtension_Ignore_f); //provides hashes to go with the paknames list
	//Cmd_AddCommand_ServerCommand ("vwep", CL_ServerExtension_Ignore_f); //invalid for nq, provides an alternative list of model precaches for vweps.
	//Cmd_AddCommand_ServerCommand ("at", CL_ServerExtension_Ignore_f); //invalid for nq, autotrack info for mvds
	Cmd_AddCommand_ServerCommand ("wps", CL_ServerExtension_Ignore_f); //ktx/cspree weapon stats
	Cmd_AddCommand_ServerCommand ("it", CL_ServerExtension_ItemTimer_f); //cspree item timers -- woods #obstimers
	Cmd_AddCommand_ServerCommand ("tinfo", CL_ServerExtension_TeamInfo_f); //ktx team info -- woods #teaminfo
	Cmd_AddCommand_ServerCommand ("dmg", CL_ServerExtension_Damage_f); //crmod damage numbers -- woods #damagenumbers
	Cmd_AddCommand_ServerCommand ("pingplreport", CL_PingPLReport_f);
	Cmd_AddCommand_ServerCommand ("pingplreport2", CL_PingPLReport2_f);
	Cmd_AddCommand_ServerCommand ("exectrigger", CL_ServerExtension_Ignore_f); //spike
	Cmd_AddCommand_ServerCommand ("csqc_progname", CL_ServerExtension_Ignore_f); //spike
	Cmd_AddCommand_ServerCommand ("csqc_progsize", CL_ServerExtension_Ignore_f); //spike
	Cmd_AddCommand_ServerCommand ("csqc_progcrc", CL_ServerExtension_Ignore_f); //spike
	Cmd_AddCommand_ServerCommand ("cl_fullpitch", CL_ServerExtension_Ignore_f); //spike
	Cmd_AddCommand_ServerCommand ("pq_fullpitch", CL_ServerExtension_Ignore_f); //spike

	Cmd_AddCommand_ServerCommand("ignorethis", CL_ServerExtension_Ignore_f); // woods crx
	Cmd_AddCommand_ServerCommand("crx_ignorethis", CL_ServerExtension_Ignore_f); // woods crx
	Cmd_AddCommand_ServerCommand("ignorethis_crx", CL_ServerExtension_Ignore_f); // woods crx
	Cmd_AddCommand_ServerCommand("init", CL_ServerExtension_Ignore_f); // woods runequake
	Cmd_AddCommand_ServerCommand("markdemo", CL_DemoMark_f); // woods #markdemo
	
	Cmd_AddCommand_ServerCommand ("cl_serverextension_download", CL_ServerExtension_Download_f); //spike
	Cmd_AddCommand_ServerCommand ("cl_downloadbegin", CL_Download_Begin_f); //spike
	Cmd_AddCommand_ServerCommand ("cl_downloadsequence", CL_Download_Sequence_f);
	Cmd_AddCommand_ServerCommand ("cl_downloadfinished", CL_Download_Finished_f); //spike
	Cmd_AddCommand ("stopdownload", CL_StopDownload_f); //spike
}
