/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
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
// host.c -- coordinates spawning and killing of local servers

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <sys/acl.h>
#elif defined(__linux__)
#include <sys/xattr.h>
#endif
#endif

#include "quakedef.h"
#include "qwatch.h"
#include "bgmusic.h"
#include "pmove.h"
#include "f_modified.h"
#include "cfgfile.h"
#include "cfghistory.h" // woods #cfghistory
#include <setjmp.h>
#include "time.h" // woods #cfgbackup

#ifdef __APPLE__
#define Host_Setjmp(env) _setjmp(env)
#define Host_Longjmp(env, value) _longjmp(env, value)
#else
#define Host_Setjmp(env) setjmp(env)
#define Host_Longjmp(env, value) longjmp(env, value)
#endif

void URI_Init(void); // woods #uri
void URI_Shutdown(void); // woods #uri
void URI_Frame(void); // woods #uri

/*

A server can allways be started, even if the system started out as a client
to a remote system.

A client can NOT be started if the system started as a dedicated server.

Memory is cleared / released when a server or client begins, not when they end.

*/

quakeparms_t *host_parms;

qboolean	host_initialized;		// true if into command execution

double		host_frametime;
double		host_time;              // woods #smoothcam
double		realtime;				// without any filtering or bounding
double		oldrealtime;			// last frame run
double		host_framestart;		// Sys_DoubleTime at the start of the current frame

int		host_framecount;

int		host_hunklevel;

int		minimum_memory;

client_t	*host_client;			// current client

jmp_buf 	host_abortserver;

byte		*host_colormap;
float	host_netinterval = 1.0/72;
static double	host_net_accumtime = 0.0;
static double	host_input_time = 0.0;
static int		host_last_wait_wake = 0;
static int		host_early_wake_streak = 0;
cvar_t	cl_lowlatency = {"cl_lowlatency", "0", CVAR_ARCHIVE | CVAR_PROTECTED};
cvar_t	host_framerate = {"host_framerate","0",CVAR_NONE};	// set for slow motion
cvar_t	host_speeds = {"host_speeds","0",CVAR_NONE};			// set for running times
cvar_t	host_maxfps = {"host_maxfps", "250", CVAR_ARCHIVE}; //johnfitz
cvar_t	cl_idlefps = {"cl_idlefps", "60", CVAR_ARCHIVE}; // #idlefps frame cap while unfocused/minimized/paused/idle, 0 = off
cvar_t	host_timescale = {"host_timescale", "0", CVAR_NONE}; //johnfitz
cvar_t	max_edicts = {"max_edicts", "15000", CVAR_NONE}; //johnfitz //ericw -- changed from 2048 to 8192, removed CVAR_ARCHIVE
cvar_t	cl_nocsqc = {"cl_nocsqc", "0", CVAR_PROTECTED};	//spike -- blocks the loading of any csqc modules
cvar_t	cl_download_csprogs = {"cl_download_csprogs", "1", CVAR_ARCHIVE|CVAR_PROTECTED};	// fetch the server's csprogs.dat into csprogsvers/<hash>.dat
cvar_t	sv_autosave = {"sv_autosave", "1", CVAR_ARCHIVE}; // woods #autosave (iw)
cvar_t	sv_autosave_interval = {"sv_autosave_interval", "30", CVAR_ARCHIVE}; // woods #autosave (iw)

cvar_t	sys_ticrate = {"sys_ticrate","0.05",CVAR_NOTIFY|CVAR_SERVERINFO}; // dedicated server -- woods
cvar_t	serverprofile = {"serverprofile","0",CVAR_NONE};

cvar_t	fraglimit = {"fraglimit","0",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	timelimit = {"timelimit","0",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	teamplay = {"teamplay","0",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	samelevel = {"samelevel","0",CVAR_SERVERINFO};
cvar_t	noexit = {"noexit","0",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	skill = {"skill","1",CVAR_SERVERINFO};			// 0 - 3
cvar_t	deathmatch = {"deathmatch","0",CVAR_SERVERINFO};	// 0, 1, or 2
cvar_t	coop = {"coop","0",CVAR_SERVERINFO};			// 0 or 1

cvar_t	pausable = {"pausable","1",CVAR_NONE};

cvar_t	developer = {"developer","0",CVAR_NONE};

static cvar_t	pr_engine = {"pr_engine", ENGINE_NAME_AND_VER, CVAR_NONE};
cvar_t	temp1 = {"temp1","0",CVAR_NONE};

cvar_t devstats = {"devstats","0",CVAR_NONE}; //johnfitz -- track developer statistics that vary every frame

cvar_t	campaign = {"campaign","0",CVAR_NONE}; // for the 2021 rerelease
cvar_t	horde = {"horde","0",CVAR_NONE}; // for the 2021 rerelease
cvar_t	sv_cheats = {"sv_cheats","0",CVAR_NONE}; // for the 2021 rerelease
cvar_t	cl_migration_schema = {"cl_migration_schema","0",CVAR_ARCHIVE}; // woods #migration

devstats_t dev_stats, dev_peakstats;
overflowtimes_t dev_overflows; //this stores the last time overflow messages were displayed, not the last time overflows occured

extern cvar_t	sv_modvote;
extern char	lastmphost[NET_NAMELEN]; // woods - connected server address
extern char demoplaying[MAX_OSPATH]; // woods for window title

void SV_Next_Map_f(void); // woods #maprotation

#define NETFPS_PROBE_DEFAULT_SECONDS	10.0
#define NETFPS_PROBE_MIN_SECONDS		1.0
#define NETFPS_PROBE_MAX_SECONDS		30.0
#define NETFPS_PROBE_DEFAULT_TARGET		72.0
#define NETFPS_PROBE_MIN_TARGET			10.0
#define NETFPS_PROBE_MAX_TARGET			150.0
#define NETFPS_PROBE_MAX_SAMPLES		32768

typedef struct
{
	qboolean	active;
	qboolean	local_server;
	qboolean	independent_wakeup;
	int			lowlatency;
	qboolean	remote_predinfo;
	qboolean	remote_pmove_seen;
	double		start_time;
	double		last_frame_time;
	double		last_work_dt;
	double		duration;
	double		target_netfps;
	int			frames;
	int			intervals;
	double		sum_dt;
	double		min_dt;
	double		max_dt;
	int			clamped_intervals;
	int			sample_count;
	qboolean	sample_limit_hit;
	double		samples[NETFPS_PROBE_MAX_SAMPLES];
	double		work_samples[NETFPS_PROBE_MAX_SAMPLES];
} netfps_probe_t;

typedef struct
{
	int			value;
	int			sends;
	double		effective_netfps;
	double		avg_send_dt;
	double		min_send_dt;
	double		max_send_dt;
	double		send_jitter;		// stddev of send spacing; low = smooth move cadence on the server
	double		min_window_netfps;	// worst ~1s window; how the value holds up during fps dips
	double		avg_late;
	double		max_late;
} netfps_probe_eval_t;

static netfps_probe_t netfps_probe;

static qboolean Host_NetfpsProbe_RemotePmove (void)
{
	/* A server emits a nonzero view-entity pmovetype only for its usingpmove
	 * path. Zero is inconclusive because MOVETYPE_NONE is also zero. */
	return !sv.active &&
		(cl.protocol_pext2 & PEXT2_PREDINFO) &&
		cl.entities && cl.viewentity > 0 && cl.viewentity < cl.num_entities &&
		cl.entities[cl.viewentity].netstate.pmovetype;
}

/*
================
Max_Edicts_f -- johnfitz
================
*/
static void Max_Edicts_f (cvar_t *var)
{
	//TODO: clamp it here?
	if (cls.state == ca_connected || sv.active)
		Con_Printf ("Changes to max_edicts will not take effect until the next time a map is loaded.\n");
}

/*
================
Max_Fps_f -- ericw
================
*/
static void Max_Fps_f (cvar_t *var)
{
	if (isDedicated)
		return;	// sys_ticrate alone paces a dedicated server

	if (var->value < 0)
	{
		if (!host_netinterval)
			Con_Printf ("Using renderer/network isolation.\n");
		host_netinterval = 1/-var->value;
		if (host_netinterval > 1/10.f)	//don't let it get too jerky for other players
			host_netinterval = 1/10.f;
		if (host_netinterval < 1/150.f)	//don't let us spam servers too often. just abusive.
			host_netinterval = 1/150.f;
	}
	else if (var->value > 72 || var->value <= 0)
	{
		if (!host_netinterval)
			Con_Printf ("Using renderer/network isolation.\n");
		host_netinterval = 1.0/72;
	}
	else
	{
		if (host_netinterval)
			Con_Printf ("Disabling renderer/network isolation.\n");
		host_netinterval = 0;
		host_net_accumtime = 0.0;

		if (var->value > 72)
			Con_Warning ("host_maxfps above 72 breaks physics.\n");
	}
}

/*
================
Max_Fps_Completion_f -- multiples of the display refresh rate, plus -72 and 0
================
*/
static void Max_Fps_Completion_f (cvar_t *cvar, const char *partial)
{
	const int	maxfps = 4000;
	int			rate = vid.refreshrate > 0 ? vid.refreshrate : 60;
	int			i;

	(void)cvar;

	Con_SetTabHintDisplayOnly (); // any number is valid: Enter must not turn 100 into 1008

	Con_AddToTabList ("-72", partial, "uncapped, 72 netfps", NULL);
	Con_AddToTabList ("0", partial, "uncapped, 72 netfps", NULL);
	for (i = 1; i * rate <= maxfps; i++)
	{
		char value[16], type[32];

		q_snprintf (value, sizeof(value), "%d", i * rate);
		if (i == 1)
			q_strlcpy (type, "refresh rate", sizeof(type));
		else
			q_snprintf (type, sizeof(type), "%dx", i);
		Con_AddToTabList (value, partial, type, NULL);
	}
}

/*
================
Host_NetfpsProbe

Samples rendered host-frame cadence and simulates the renderer/network
isolation accumulator to suggest a negative host_maxfps value.
================
*/
static void Host_NetfpsProbe_Usage (void)
{
	Con_Printf ("usage: netfps_probe [seconds] [target_netfps]\n");
	Con_Printf ("Defaults: %.0f seconds, %.0f target netfps.\n",
				NETFPS_PROBE_DEFAULT_SECONDS, NETFPS_PROBE_DEFAULT_TARGET);
	Con_Printf ("Run after connecting and entering a map, then move and fight normally.\n");
	Con_Printf ("Examples:\n");
	Con_Printf ("  netfps_probe          use the defaults\n");
	Con_Printf ("  netfps_probe 15       sample for 15 seconds\n");
	Con_Printf ("  netfps_probe 15 150   test a 150 netfps target for 15 seconds\n");
	Con_Printf ("  netfps_probe stop     stop an active probe\n");
}

static void Host_NetfpsProbe_Completion (const char *partial)
{
	if (Cmd_Argc () == 2)
	{
		Con_AddToTabList ("5", partial, "seconds", NULL);
		Con_AddToTabList ("10", partial, "seconds (default)", NULL);
		Con_AddToTabList ("15", partial, "seconds", NULL);
		Con_AddToTabList ("30", partial, "seconds (maximum)", NULL);
		Con_AddToTabList ("stop", partial, "stop active probe", NULL);
		Con_AddToTabList ("cancel", partial, "stop active probe", NULL);
		Con_AddToTabList ("help", partial, "show usage", NULL);
	}
	else if (Cmd_Argc () == 3)
	{
		Con_AddToTabList ("72", partial, "compatibility rate", NULL);
		Con_AddToTabList ("100", partial, "target netfps", NULL);
		Con_AddToTabList ("125", partial, "target netfps", NULL);
		Con_AddToTabList ("144", partial, "target netfps", NULL);
		Con_AddToTabList ("150", partial, "maximum target", NULL);
	}
}

static int Host_NetfpsProbe_CompareDouble (const void *a, const void *b)
{
	double da = *(const double *)a;
	double db = *(const double *)b;

	if (da < db)
		return -1;
	if (da > db)
		return 1;
	return 0;
}

static void Host_NetfpsProbe_RecordSend (netfps_probe_eval_t *eval, double *send_sum, double *send_sq_sum,
	double *late_sum, int *window_sends, double send_elapsed, double late)
{
	eval->sends++;
	(*window_sends)++;
	*send_sum += send_elapsed;
	*send_sq_sum += send_elapsed * send_elapsed;
	*late_sum += late;
	if (!eval->min_send_dt || send_elapsed < eval->min_send_dt)
		eval->min_send_dt = send_elapsed;
	if (send_elapsed > eval->max_send_dt)
		eval->max_send_dt = send_elapsed;
	if (late > eval->max_late)
		eval->max_late = late;
}

static void Host_NetfpsProbe_Evaluate (int value, netfps_probe_eval_t *eval)
{
	double interval = 1.0 / value;
	double accum = 0.0;
	double total = 0.0;
	double send_sum = 0.0;
	double send_sq_sum = 0.0;
	double send_elapsed = 0.0;
	double late_sum = 0.0;
	double window_time = 0.0;
	int window_sends = 0;
	int i;

	memset (eval, 0, sizeof(*eval));
	eval->value = value;
	eval->min_window_netfps = -1.0;

	for (i = 0; i < netfps_probe.sample_count; i++)
	{
		double wall_dt = netfps_probe.samples[i];
		// the engine clamps each frame's accumulator contribution to 0.2s
		double accum_dt = q_min (wall_dt, 0.2);

		// Keep wall time separate: a hitch still delays the next move even
		// though the isolation accumulator advances by at most 0.2 seconds.
		total += wall_dt;
		window_time += wall_dt;

		if (netfps_probe.independent_wakeup && !netfps_probe.local_server)
		{
			double work_dt = CLAMP (0.0, netfps_probe.work_samples[i], wall_dt);
			double sleep_dt = wall_dt - work_dt;
			double work_accum = q_min (work_dt, 0.2);

			// Busy work cannot be interrupted by a sleep wakeup; if the
			// interval expires during busy work, the send fires when work ends.
			send_elapsed += work_dt;
			accum += work_accum;
			if (accum >= interval)
			{
				double late = accum - interval;
				Host_NetfpsProbe_RecordSend (eval, &send_sum, &send_sq_sum, &late_sum,
					&window_sends, send_elapsed, late);
				accum = fmod (accum, interval);
				send_elapsed = 0.0;
			}

			// Sleep time in Host_Throttle can be interrupted right on schedule.
			while (sleep_dt > 0.0)
			{
				double need = interval - accum;
				if (need <= 0.0)
					need = interval;
				if (sleep_dt + 1e-12 >= need)
				{
					send_elapsed += need;
					sleep_dt -= need;
					if (sleep_dt < 0.0)
						sleep_dt = 0.0;
					Host_NetfpsProbe_RecordSend (eval, &send_sum, &send_sq_sum, &late_sum,
						&window_sends, send_elapsed, 0.0);
					accum = 0.0;
					send_elapsed = 0.0;
				}
				else
				{
					accum += q_min (sleep_dt, 0.2);
					send_elapsed += sleep_dt;
					sleep_dt = 0.0;
				}
			}
		}
		else
		{
			send_elapsed += wall_dt;
			accum += accum_dt;
			if (accum >= interval)
			{
				double late = accum - interval;
				Host_NetfpsProbe_RecordSend (eval, &send_sum, &send_sq_sum, &late_sum,
					&window_sends, send_elapsed, late);
				accum = 0.0;
				send_elapsed = 0.0;
			}
		}
		if (window_time >= 1.0)
		{
			// A single interval spanning a full second necessarily contains
			// a one-second window with no sends, even if one occurs at its end.
			double rate = (wall_dt >= 1.0) ? 0.0 : window_sends / window_time;
			if (eval->min_window_netfps < 0.0 || rate < eval->min_window_netfps)
				eval->min_window_netfps = rate;
			window_time = 0.0;
			window_sends = 0;
		}
	}
	if (window_time >= 0.5)
	{
		double rate = window_sends / window_time;
		if (eval->min_window_netfps < 0.0 || rate < eval->min_window_netfps)
			eval->min_window_netfps = rate;
	}

	if (total > 0.0)
		eval->effective_netfps = eval->sends / total;
	if (eval->min_window_netfps < 0.0)
		eval->min_window_netfps = eval->effective_netfps;
	if (eval->sends > 0)
	{
		double variance;

		eval->avg_send_dt = send_sum / eval->sends;
		eval->avg_late = late_sum / eval->sends;
		variance = send_sq_sum / eval->sends - eval->avg_send_dt * eval->avg_send_dt;
		eval->send_jitter = (variance > 0.0) ? sqrt (variance) : 0.0;
	}
}

static qboolean Host_NetfpsProbe_EvalBetter (const netfps_probe_eval_t *candidate, const netfps_probe_eval_t *best)
{
	if (!candidate->sends)
		return false;
	if (!best->sends)
		return true;
	// rate the candidate holds through fps dips beats a higher but flaky average
	if (candidate->min_window_netfps > best->min_window_netfps + 0.5)
		return true;
	if (candidate->min_window_netfps < best->min_window_netfps - 0.5)
		return false;
	if (candidate->effective_netfps > best->effective_netfps + 0.25)
		return true;
	if (candidate->effective_netfps < best->effective_netfps - 0.25)
		return false;
	// steadier send pacing is easier on the server than a marginally higher rate
	if (candidate->send_jitter < best->send_jitter - 0.0001)
		return true;
	if (candidate->send_jitter > best->send_jitter + 0.0001)
		return false;
	if (candidate->max_late < best->max_late - 0.00025)
		return true;
	if (candidate->max_late > best->max_late + 0.00025)
		return false;
	if (candidate->avg_late < best->avg_late - 0.00025)
		return true;
	if (candidate->avg_late > best->avg_late + 0.00025)
		return false;
	// prefer the value whose nominal rate matches what it actually delivers
	return candidate->value < best->value;
}

static qboolean Host_NetfpsProbe_EvalCloser (const netfps_probe_eval_t *candidate, const netfps_probe_eval_t *best, double target)
{
	double candidate_diff, best_diff;

	if (!candidate->sends)
		return false;
	if (!best->sends)
		return true;

	candidate_diff = fabs (candidate->effective_netfps - target);
	best_diff = fabs (best->effective_netfps - target);

	if (candidate_diff < best_diff - 0.25)
		return true;
	if (candidate_diff > best_diff + 0.25)
		return false;
	if (candidate->send_jitter < best->send_jitter - 0.0001)
		return true;
	if (candidate->send_jitter > best->send_jitter + 0.0001)
		return false;
	if (candidate->max_late < best->max_late - 0.00025)
		return true;
	if (candidate->max_late > best->max_late + 0.00025)
		return false;
	return candidate->value < best->value;
}

static void Host_NetfpsProbe_Report (void)
{
	double avg_dt, avgfps, minfps, maxfps, p95_dt = 0.0, p95fps = 0.0;
	double target;
	int target_value, safe_target, i;
	const netfps_probe_eval_t *recommendation;
	netfps_probe_eval_t requested, safe, closest, candidate;

	if (netfps_probe.intervals < 10 || netfps_probe.sum_dt <= 0.0 || netfps_probe.sample_count < 10)
	{
		Con_Printf ("netfps_probe: not enough frame samples; try again while the game is rendering normally.\n");
		return;
	}

	avg_dt = netfps_probe.sum_dt / netfps_probe.intervals;
	avgfps = netfps_probe.intervals / netfps_probe.sum_dt;
	minfps = (netfps_probe.max_dt > 0.0) ? 1.0 / netfps_probe.max_dt : 0.0;
	maxfps = (netfps_probe.min_dt > 0.0) ? 1.0 / netfps_probe.min_dt : 0.0;
	target = CLAMP (NETFPS_PROBE_MIN_TARGET, netfps_probe.target_netfps, NETFPS_PROBE_MAX_TARGET);
	target_value = CLAMP ((int)NETFPS_PROBE_MIN_TARGET, Q_rint(target), (int)NETFPS_PROBE_MAX_TARGET);
	safe_target = q_min (target_value, 72);

	Host_NetfpsProbe_Evaluate (target_value, &requested);
	memset (&safe, 0, sizeof(safe));
	for (i = (int)NETFPS_PROBE_MIN_TARGET; i <= safe_target; i++)
	{
		Host_NetfpsProbe_Evaluate (i, &candidate);
		if (Host_NetfpsProbe_EvalBetter (&candidate, &safe))
			safe = candidate;
	}
	memset (&closest, 0, sizeof(closest));
	for (i = (int)NETFPS_PROBE_MIN_TARGET; i <= (int)NETFPS_PROBE_MAX_TARGET; i++)
	{
		Host_NetfpsProbe_Evaluate (i, &candidate);
		if (Host_NetfpsProbe_EvalCloser (&candidate, &closest, target))
			closest = candidate;
	}

	qsort (netfps_probe.samples, netfps_probe.sample_count, sizeof(netfps_probe.samples[0]), Host_NetfpsProbe_CompareDouble);
	p95_dt = netfps_probe.samples[(int)(0.95 * (netfps_probe.sample_count - 1))];
	if (p95_dt > 0.0)
		p95fps = 1.0 / p95_dt;

	Con_Printf ("\nnetfps_probe result\n");
	Con_Printf ("netfps_probe: sampled %.1f seconds, %d frames.\n",
				netfps_probe.sum_dt, netfps_probe.frames);
	Con_Printf ("netfps_probe: render avg %.1f fps (%.2f ms).\n",
				avgfps, avg_dt * 1000.0);
	Con_Printf ("netfps_probe: render floor %.1f fps 95%%, worst %.1f fps, peak %.1f fps.\n",
				p95fps, minfps, maxfps);
	if (netfps_probe.local_server)
		Con_Printf ("netfps_probe: mode: local/listen server; netfps is also the server physics rate.\n");
	else if (netfps_probe.remote_pmove_seen)
		Con_Printf ("netfps_probe: mode: remote server with per-move player processing confirmed.\n");
	else if (netfps_probe.remote_predinfo)
	{
		Con_Printf ("netfps_probe: mode: remote server with prediction protocol, but per-move processing was not observed.\n");
		Con_Printf ("netfps_probe: note: probe while actively spawned if you expected per-move processing.\n");
	}
	else
		Con_Printf ("netfps_probe: mode: remote server; per-move processing could not be confirmed.\n");
	if (!netfps_probe.local_server)
		Con_Printf ("netfps_probe: scheduler: %s (cl_lowlatency %d).\n",
					netfps_probe.independent_wakeup ? "low-latency wakeups" : "render-coupled", netfps_probe.lowlatency);

	Con_Printf ("\nnetfps_probe: requested host_maxfps -%d estimates %.1f netfps (%.1f in worst second).\n",
				target_value, requested.effective_netfps, requested.min_window_netfps);
	Con_Printf ("netfps_probe: requested avg send %.2f ms, jitter %.2f ms, max late %.2f ms.\n",
				requested.avg_send_dt * 1000.0, requested.send_jitter * 1000.0, requested.max_late * 1000.0);
	if (requested.effective_netfps < target - 0.5)
		Con_Printf ("netfps_probe: note: the sampled render cadence cannot sustain %.1f netfps; host_maxfps -%d is estimated at %.1f netfps.\n",
				target, target_value, requested.effective_netfps);

	Con_Printf ("\n");
	Con_Printf ("netfps_probe: conservative command: host_maxfps -%d\n", safe.value);
	Con_Printf ("netfps_probe: conservative estimate: %.1f netfps (%.1f in worst second).\n",
				safe.effective_netfps, safe.min_window_netfps);
	Con_Printf ("netfps_probe: conservative avg send %.2f ms, jitter %.2f ms, max late %.2f ms.\n",
				safe.avg_send_dt * 1000.0, safe.send_jitter * 1000.0, safe.max_late * 1000.0);
	if (closest.value != safe.value)
	{
		Con_Printf ("\n");
		Con_Printf ("netfps_probe: closest-to-target command: host_maxfps -%d\n", closest.value);
		Con_Printf ("netfps_probe: closest estimate: %.1f netfps (%.1f in worst second).\n",
					closest.effective_netfps, closest.min_window_netfps);
		Con_Printf ("netfps_probe: closest avg send %.2f ms, jitter %.2f ms, max late %.2f ms.\n",
					closest.avg_send_dt * 1000.0, closest.send_jitter * 1000.0, closest.max_late * 1000.0);
		if (closest.value > 72)
		{
			if (netfps_probe.local_server)
				Con_Printf ("netfps_probe: note: above 72 changes local server physics; use conservative for compatibility.\n");
			else if (netfps_probe.remote_pmove_seen)
				Con_Printf ("netfps_probe: note: the server reports per-move processing; a higher rate does not change local physics, but increases packet traffic and may be limited by server policy.\n");
			else
				Con_Printf ("netfps_probe: note: without confirmed per-move processing, a quick button tap can be overwritten when multiple moves arrive before one physics tick; use conservative for compatibility.\n");
		}
	}
	if (safe.effective_netfps < target - 0.5)
	{
		Con_Printf ("\n");
		Con_Printf ("netfps_probe: note: values up to 72 cannot cleanly reach %.1f netfps with this render cadence.\n", target);
	}
	if (netfps_probe.sample_limit_hit)
		Con_Printf ("netfps_probe: note: sample buffer filled; result uses the first %d intervals.\n", NETFPS_PROBE_MAX_SAMPLES);
	if (netfps_probe.clamped_intervals)
		Con_Printf ("netfps_probe: note: %d frame %s exceeded 200 ms; the recommendation includes %s.\n",
					netfps_probe.clamped_intervals,
					netfps_probe.clamped_intervals == 1 ? "interval" : "intervals",
					netfps_probe.clamped_intervals == 1 ? "it" : "them");
	recommendation = (!netfps_probe.local_server && netfps_probe.remote_pmove_seen) ? &closest : &safe;
	Con_Printf ("\nnetfps_probe: final recommendation: ^mhost_maxfps^m -^g%d^d%s\n",
				recommendation->value,
				recommendation == &closest && closest.value > 72 ? " (remote low-latency mode)" : "");
	Con_Printf ("netfps_probe: final estimate: %.1f netfps (%.1f in worst second).\n",
				recommendation->effective_netfps, recommendation->min_window_netfps);
	Con_Printf ("\n");
}

static void Host_NetfpsProbe_Frame (void)
{
	double now, dt;

	if (!netfps_probe.active)
		return;
	if (cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback || cls.timedemo)
	{
		netfps_probe.active = false;
		Con_Printf ("netfps_probe: canceled because the connection or map changed.\n");
		return;
	}

	now = realtime;
	if (Host_NetfpsProbe_RemotePmove ())
		netfps_probe.remote_pmove_seen = true;
	if (netfps_probe.last_frame_time > 0.0)
	{
		dt = now - netfps_probe.last_frame_time;
		if (dt > 0.0)
		{
			netfps_probe.intervals++;
			netfps_probe.sum_dt += dt;
			netfps_probe.work_samples[netfps_probe.sample_count] = netfps_probe.last_work_dt;
			netfps_probe.samples[netfps_probe.sample_count++] = dt;
			if (dt > 0.2)
				netfps_probe.clamped_intervals++;
			if (!netfps_probe.min_dt || dt < netfps_probe.min_dt)
				netfps_probe.min_dt = dt;
			if (dt > netfps_probe.max_dt)
				netfps_probe.max_dt = dt;
		}
	}
	netfps_probe.last_frame_time = now;
	netfps_probe.frames++;

	if (netfps_probe.sample_count >= NETFPS_PROBE_MAX_SAMPLES ||
		now - netfps_probe.start_time >= netfps_probe.duration)
	{
		netfps_probe.sample_limit_hit = netfps_probe.sample_count >= NETFPS_PROBE_MAX_SAMPLES;
		netfps_probe.active = false;
		Host_NetfpsProbe_Report ();
	}
}

static void Host_NetfpsProbe_f (void)
{
	int argc = Cmd_Argc ();
	double duration = NETFPS_PROBE_DEFAULT_SECONDS;
	double target = NETFPS_PROBE_DEFAULT_TARGET;

	if (argc >= 2 &&
		(!q_strcasecmp (Cmd_Argv(1), "stop") ||
		 !q_strcasecmp (Cmd_Argv(1), "cancel")))
	{
		if (netfps_probe.active)
		{
			netfps_probe.active = false;
			Con_Printf ("netfps_probe: stopped.\n");
		}
		else
			Con_Printf ("netfps_probe: not running.\n");
		return;
	}

	if (argc > 3 ||
		(argc >= 2 && (!q_strcasecmp (Cmd_Argv(1), "?") ||
					   !q_strcasecmp (Cmd_Argv(1), "help"))))
	{
		Host_NetfpsProbe_Usage ();
		return;
	}

	if (cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback || cls.timedemo)
	{
		Con_Printf ("netfps_probe: run this after connecting and entering a map.\n");
		if (cls.demoplayback || cls.timedemo)
			Con_Printf ("netfps_probe: demo playback/timedemo timing is not useful for netfps calibration.\n");
		Host_NetfpsProbe_Usage ();
		return;
	}

	if (argc >= 2)
		duration = Q_atof (Cmd_Argv(1));
	if (argc >= 3)
		target = Q_atof (Cmd_Argv(2));

	if (!isfinite (duration) || !isfinite (target) || duration <= 0.0 || target <= 0.0)
	{
		Host_NetfpsProbe_Usage ();
		return;
	}

	memset (&netfps_probe, 0, sizeof(netfps_probe));
	netfps_probe.active = true;
	netfps_probe.local_server = sv.active;
	netfps_probe.independent_wakeup = !sv.active && cl_lowlatency.value > 0;
	netfps_probe.lowlatency = (int)cl_lowlatency.value;
	netfps_probe.remote_predinfo = !sv.active && (cl.protocol_pext2 & PEXT2_PREDINFO);
	netfps_probe.remote_pmove_seen = Host_NetfpsProbe_RemotePmove ();
	netfps_probe.start_time = realtime;
	netfps_probe.duration = CLAMP (NETFPS_PROBE_MIN_SECONDS, duration, NETFPS_PROBE_MAX_SECONDS);
	netfps_probe.target_netfps = CLAMP (NETFPS_PROBE_MIN_TARGET, target, NETFPS_PROBE_MAX_TARGET);

	Con_Printf ("netfps_probe: sampling %.1f seconds for %.1f target netfps\n",
				netfps_probe.duration, netfps_probe.target_netfps);
	Con_Printf ("netfps_probe: move and fight normally while sampling; an idle probe overestimates what your fps can sustain.\n");
	if (host_maxfps.value > 0)
		Con_Printf ("netfps_probe: host_maxfps is currently capping render fps; this will be included in the measurement.\n");
}

/*
================
Host_EndGame
================
*/
void Host_EndGame (const char *message, ...)
{
	va_list		argptr;
	char		string[1024];

	va_start (argptr,message);
	q_vsnprintf (string, sizeof(string), message, argptr);
	va_end (argptr);
	R_TeleportAbort();
	Con_DPrintf ("Host_EndGame: %s\n",string);

	PR_SwitchQCVM(NULL);
	Cmd_ResetUntrusted ();	// woods #remotecmd -- the longjmp skips the executing command's restore

	/* woods -- reenable screen updates, as Host_Error does.  Whatever load was
	   in progress is over, and nothing else released the plaque here: a demo
	   that raises one for a map change and then ends before the next signon
	   (a truncated or corrupt file) used to sit on the frozen frame for the
	   full 60s watchdog.  Abort, not End, so the caller's reason stays on
	   screen.  The CL_NextDemo below raises a fresh plaque for the next demo. */
	SCR_AbortLoadingPlaque ();

	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_EndGame: %s\n",string);	// dedicated servers exit

	if (cls.demonum != -1 && !cls.timedemo)
		CL_NextDemo ();
	else
		CL_Disconnect ();

	COM_AbortLoadCache ();
	Host_Longjmp (host_abortserver, 1);
}

/*
================
Host_Error

This shuts down both the client and server
================
*/
void Host_Error (const char *error, ...)
{
	va_list		argptr;
	char		string[1024];
	static	qboolean inerror = false;

	if (inerror)
		Sys_Error ("Host_Error: recursively entered");
	inerror = true;
	R_TeleportAbort();

	if (cl.qcvm.progs)
	{
		r_csqc_scissor_active = false;
		glDisable(GL_SCISSOR_TEST);	//equivelent to drawresetcliparea, to reset any damage if we crashed in csqc.
	}
	cl.qcvm.extfuncs.CSQC_UpdateView = 0; //its going down. don't let it incercept any of the dumb prints etc here.
	cl.qcvm.extfuncs.CSQC_Shutdown = 0;	//also a common cause of recursive errors. don't give it a chance.
	if (qcvm == &cls.menu_qcvm)
		MQC_Shutdown();
	PR_SwitchQCVM(NULL);
	Cmd_ResetUntrusted ();	// woods #remotecmd -- the longjmp skips the executing command's restore

	SCR_EndLoadingPlaque ();		// reenable screen updates

	va_start (argptr,error);
	q_vsnprintf (string, sizeof(string), error, argptr);
	va_end (argptr);
	Con_Printf ("Host_Error: %s\n",string);

	Con_Redirect(NULL);

	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_Error: %s\n",string);	// dedicated servers exit

	CL_Disconnect ();
	cls.demonum = -1;
	cl.intermission = 0; //johnfitz -- for errors during intermissions (changelevel with no map found, etc.)

	CL_ClearState ();	//spike: stuff died. clean it up. mostly doing this to strip away any csqc still execing.

	inerror = false;

	COM_AbortLoadCache ();
	Host_Longjmp (host_abortserver, 1);
}

/*
================
Host_FindMaxClients
================
*/
void	Host_FindMaxClients (void)
{
	int		i;

	svs.maxclients = 1;

	i = COM_CheckParm ("-dedicated");
	if (i)
	{
		cls.state = ca_dedicated;
		if (i != (com_argc - 1))
		{
			svs.maxclients = Q_atoi (com_argv[i+1]);
		}
		else
			svs.maxclients = 16;
	}
	else
		cls.state = ca_disconnected;

	i = COM_CheckParm ("-listen");
	if (i)
	{
		if (cls.state == ca_dedicated)
			Sys_Error ("Only one of -dedicated or -listen can be specified");
		if (i != (com_argc - 1))
			svs.maxclients = Q_atoi (com_argv[i+1]);
		else
			svs.maxclients = 16;
	}
	if (svs.maxclients < 1)
		svs.maxclients = 16;
	else if (svs.maxclients > MAX_SCOREBOARD)
		svs.maxclients = MAX_SCOREBOARD;

	if (isDedicated)
		host_netinterval = 0;	// every dedicated frame is a server tick

	svs.maxclientslimit = MAX_SCOREBOARD;
	svs.clients = (struct client_s *) Hunk_AllocName (svs.maxclientslimit*sizeof(client_t), "clients");

	if (svs.maxclients > 1)
		Cvar_SetQuick (&deathmatch, "1");
	else
		Cvar_SetQuick (&deathmatch, "0");
}

#define HOST_VERSION_GITHUB_TIMEOUT_MS 2000

typedef struct
{
    int section;
} host_version_print_t;

static void Host_Version_PrintLocal(versionsection_t section, const char* label,
    const char* value, void* userdata)
{
    host_version_print_t* print = (host_version_print_t*)userdata;

    if (print->section != section)
    {
        Con_Printf("\n^m%s^m\n\n", M_Version_SectionName(section));
        print->section = section;
    }

    Con_Printf("%-24s %s\n", label, value);
}

void Host_Version_f(void)
{
	versionremoteinfo_t release;
	versionremoteinfo_t commit;
	qboolean github_complete;
    host_version_print_t print = {-1};
    char release_text[160];
    char commit_text[160];

	github_complete = M_Version_WaitForGitHubInfo(&release, &commit, HOST_VERSION_GITHUB_TIMEOUT_MS);
    M_Version_EnumerateLocal(Host_Version_PrintLocal, &print);

	Con_Printf("\n^mGitHub QSS-M Versions^m\n\n");
    M_Version_FormatRemoteInfo(&release, false,
        github_complete ? "checking..." : "timeout", release_text, sizeof(release_text));
    M_Version_FormatRemoteInfo(&commit, true,
        github_complete ? "checking..." : "timeout", commit_text, sizeof(commit_text));
    Con_Printf("%-24s %s\n", "Latest release", release_text);
    Con_Printf("%-24s %s\n", "Latest commit", commit_text);

	Con_Printf("\n");
}

/* cvar callback functions : */
void Host_Callback_Notify (cvar_t *var)
{
	if (sv.active)
		SV_BroadcastPrintf ("\"%s\" changed to \"%s\"\n", var->name, var->string);
}

static void Host_Modvote_GateChanged(cvar_t *var)
{
	if (sv_modvote.value < 1.0f || coop.value < 1.0f)
		Host_Modvote_Reset();
}

char dequake[256];	// JPG 1.05 // woods for #iplog to work

/*
=======================
Host_InitDeQuake // woods for #iplog to work
======================
*/
void Host_InitDeQuake (void)
{
	int i;

	for (i = 1; i < 12; i++)
		dequake[i] = '#';
	dequake[9] = 9;
	dequake[10] = 10;
	dequake[13] = 13;
	dequake[12] = ' ';
	dequake[1] = dequake[5] = dequake[14] = dequake[15] = dequake[28] = '.';
	dequake[16] = '[';
	dequake[17] = ']';
	for (i = 0; i < 10; i++)
		dequake[18 + i] = '0' + i;
	dequake[29] = '<';
	dequake[30] = '-';
	dequake[31] = '>';
	for (i = 32; i < 128; i++)
		dequake[i] = i;
	for (i = 0; i < 128; i++)
		dequake[i + 128] = dequake[i];
	dequake[128] = '(';
	dequake[129] = '=';
	dequake[130] = ')';
	dequake[131] = '*';
	dequake[141] = '>';
}

/*
===============
Startup_Place -- woods #onload (inspired by ezquake)

Customize the initial behavior of the game client based on user
preferences stored in cl_onload
===============
*/
void Startup_Place (void)
{
	extern cvar_t cl_onload;
	extern cvar_t cl_demoreel;
	const char* cmd = cl_onload.string;

	// Early return for empty or default "menu" command
	if (!cmd[0] || !q_strcasecmp(cmd, "menu"))
		return;

	// Define blocked commands that could cause loops or crashes
	const char* blocked_cmds[] = {
		"quit",
		"startup",
		NULL
	};

	// Check for blocked commands
	for (int i = 0; blocked_cmds[i]; i++) {
		if (!q_strcasecmp(cmd, blocked_cmds[i])) {
			Con_DPrintf("cl_onload: command '%s' is not allowed\n", blocked_cmds[i]);
			return;
		}
	}

	// Define command mappings
	struct {
		const char* name;
		const char* command;
	} command_map[] = {
		{"browser", "menu_slist"},
		{"bookmarks", "menu_bookmarks"},
		{"save", "menu_load"},
		{"history", "menu_history"},
		{NULL, NULL}
	};

	// Check for special commands first
	if (!q_strcasecmp(cmd, "console")) {
		key_dest = key_console;
		return;
	}
	if (!q_strcasecmp(cmd, "demo")) {
		key_dest = (cl_demoreel.value) ? key_game : key_menu;
		return;
	}

	// Look up command in mapping table
	for (int i = 0; command_map[i].name != NULL; i++) {
		if (!q_strcasecmp(cmd, command_map[i].name)) {
			Cbuf_AddText(va("%s\n", command_map[i].command));
			return;
		}
	}

	// Handle command with potential arguments
	const char* space = strchr(cmd, ' ');
	if (space) {
		// We have a command with arguments
		char command[128];
		int cmdlen = space - cmd;

		if (cmdlen < sizeof(command)) {
			memcpy(command, cmd, cmdlen);
			command[cmdlen] = '\0';

			// Check if the first word is a valid command
			if (Cmd_Exists(command)) {
				Cbuf_AddText(va("%s\n", cmd));  // Use full command string with args
				return;
			}
			key_dest = key_console;
			Con_DPrintf("cl_onload command does not exist: %s\n", command);
			return;
		}
	}

	// Handle single word command
	if (Cmd_Exists(cmd)) {
		Cbuf_AddText(va("%s\n", cmd));
		return;
	}

	// Command not found
	key_dest = key_console;
	Con_DPrintf("cl_onload command does not exist: %s\n", cmd);
}

/*
===============
Host_Startup_f -- woods #onload
===============
*/
void Host_Startup_f (void)
{
	Startup_Place ();
}

static qboolean host_startup_config_pending;

static void Host_FinishStartupConfig_f (void)
{
	if (!host_startup_config_pending || Cmd_IsUntrusted ())
		return;
	host_startup_config_pending = false;
	Cvar_MarkArchiveSaved ();
	CvarHist_CheckUpdateOnStartup (); // woods #cvarhistory
}

/*
=======================
Host_InitLocal
======================
*/
void Host_InitLocal (void)
{
	Cmd_AddCommand ("version", Host_Version_f);
	Cmd_AddCommand ("svnextmap", SV_Next_Map_f); // woods #maprotation
	Cmd_AddCommand ("startup", Host_Startup_f); // woods #onload
	Cmd_AddCommand ("__startupconfigdone", Host_FinishStartupConfig_f);
	Cmd_AddCommand ("host_cvar_migrate", Host_RunCvarMigrations); // woods #migration
	FrameCapture_Init (); // woods #framecapture
	Cmd_AddCommand ("netfps_probe", Host_NetfpsProbe_f);
	{
		cmd_function_t *netfps_probe_cmd = Cmd_FindCommand ("netfps_probe");
		if (netfps_probe_cmd)
			netfps_probe_cmd->completion = Host_NetfpsProbe_Completion;
	}

	Host_InitCommands ();

	Cvar_RegisterVariable (&pr_engine);
	Cvar_RegisterVariable (&host_framerate);
	Cvar_RegisterVariable (&host_speeds);
	Cvar_RegisterVariable (&host_maxfps); //johnfitz
	Cvar_RegisterVariable (&cl_idlefps); // #idlefps
	Cvar_RegisterVariable (&cl_lowlatency);
	Cvar_SetCallback (&cl_lowlatency, CL_LowLatency_f);
	Cvar_SetCallback (&host_maxfps, Max_Fps_f);
	Cvar_SetCompletion (&host_maxfps, Max_Fps_Completion_f);
	Cvar_RegisterVariable (&host_timescale); //johnfitz

	Cvar_RegisterVariable (&cl_nocsqc);	//spike
	Cvar_RegisterVariable (&cl_download_csprogs);
	Cvar_RegisterVariable (&max_edicts); //johnfitz
	Cvar_SetCallback (&max_edicts, Max_Edicts_f);
	Cvar_RegisterVariable (&devstats); //johnfitz

	Cvar_RegisterVariable (&sys_ticrate);
	Cvar_SetCallback (&sys_ticrate, Host_Callback_Notify); // woods
	Cvar_RegisterVariable (&sys_throttle);
	Cvar_RegisterVariable (&sys_dedmouse_capture);
	Cvar_RegisterVariable (&serverprofile);

	Cvar_RegisterVariable (&fraglimit);
	Cvar_RegisterVariable (&timelimit);
	Cvar_RegisterVariable (&teamplay);
	Cvar_SetCallback (&fraglimit, Host_Callback_Notify);
	Cvar_SetCallback (&timelimit, Host_Callback_Notify);
	Cvar_SetCallback (&teamplay, Host_Callback_Notify);
	Cvar_RegisterVariable (&samelevel);
	Cvar_RegisterVariable (&noexit);
	Cvar_SetCallback (&noexit, Host_Callback_Notify);
	Cvar_RegisterVariable (&skill);
	Cvar_RegisterVariable (&developer);
	Cvar_RegisterVariable (&coop);
	Cvar_RegisterVariable (&deathmatch);
	Cvar_RegisterVariable (&sv_modvote);
	Cvar_SetCallback (&coop, Host_Modvote_GateChanged);
	Cvar_SetCallback (&sv_modvote, Host_Modvote_GateChanged);

	Cvar_RegisterVariable (&campaign);
	Cvar_RegisterVariable (&horde);
	Cvar_RegisterVariable (&sv_cheats);
	Cvar_RegisterVariable (&cl_migration_schema); // woods #migration

	Cvar_RegisterVariable (&pausable);

	Cvar_RegisterVariable (&temp1);
	QWatch_InitLocal();

	Host_FindMaxClients ();

	host_time = 1.0;		// so a think at time 0 won't get called // woods #smoothcam
	Host_InitDeQuake ();	// JPG 1.05 - initialize dequake array // for #iplog woods
}

/************************* PRINTING FUNCTIONS from ezquake *************************/ // woods #configprint

#define CONFIG_WIDTH 100

static void Config_PrintBorder(FILE* f)
{
	char buf[CONFIG_WIDTH + 1] = { 0 };

	if (!buf[0]) {
		memset(buf, '/', CONFIG_WIDTH);
		buf[CONFIG_WIDTH] = 0;
	}
	fprintf(f, "%s\n", buf);
}

static void Config_PrintLine(FILE* f, char* title, int width)
{
	char buf[CONFIG_WIDTH + 1] = { 0 };
	int title_len, i;

	width = bound(1, width, CONFIG_WIDTH << 3);

	for (i = 0; i < width; i++)
		buf[i] = buf[CONFIG_WIDTH - 1 - i] = '/';
	memset(buf + width, ' ', CONFIG_WIDTH - 2 * width);
	if (strlen(title) > CONFIG_WIDTH - (2 * width + 4))
		title = "Config_PrintLine : TITLE TOO BIG";
	title_len = strlen(title);
	memcpy(buf + width + ((CONFIG_WIDTH - title_len - 2 * width) >> 1), title, title_len);
	buf[CONFIG_WIDTH] = 0;
	fprintf(f, "%s\n", buf);
}

static void Config_PrintHeading(FILE* f, char* title)
{
	fprintf(f, "\n");
	Config_PrintBorder(f);
	Config_PrintLine(f, "", 2);
	Config_PrintLine(f, title, 2);
	Config_PrintLine(f, "", 2);
	Config_PrintBorder(f);
	fprintf(f, "\n");
}

/*
=============================================================================

CONFIG COMMENT PRESERVATION -- woods #cfgcomments

When the config is rewritten, comments the user added are carried over:
 - full-line "//" comments directly above a line stay above that line
 - a trailing "// ..." at the end of a line stays on that line
Comments whose line is no longer written (unbound key, removed alias,
hand-added command, ...) are kept in a section at the end of the file.

=============================================================================
*/

typedef struct
{
	char		*key;		// "<type> <name>" (only "cmd" names are lowercased)
	char		*leading;	// full-line comments above the entry, each '\n' terminated
	char		*trailing;	// end-of-line comment, starting with "//"
	char		*command;	// original command text, used for orphaned trailing comments
	qboolean	used;
} cfgcomment_t;

static cfgcomment_t	*cfg_comments;
static int			cfg_numcomments, cfg_maxcomments;
static cfgcomment_t	*cfg_activeentry;	// entry currently being written by Begin/End
static char			*cfg_orphans;		// comments from lines with no identifiable command
static char			*cfg_tailcomments;	// comments after the last command line

#define CFG_NOTE_KEEP		"// Comments added above a line, or at the end of it (// like this), are kept when this file is saved."
#define CFG_NOTE_ORPHANED	"// Comments whose line is no longer written (unbound key, removed alias, etc). Safe to delete."

static char *Config_StrDupLen (const char *s, size_t len)
{
	char *p = (char *) malloc (len + 1);
	if (!p)
		return NULL;
	memcpy (p, s, len);
	p[len] = 0;
	return p;
}

// appends text (plus a newline if addnewline) to a malloc'd string
static qboolean Config_AppendText (char **dst, const char *text, qboolean addnewline)
{
	size_t dstlen = *dst ? strlen (*dst) : 0;
	size_t textlen = strlen (text);
	char *p;

	if (textlen > SIZE_MAX - dstlen - 2)
		return false;
	p = (char *) realloc (*dst, dstlen + textlen + 2);
	if (!p)
		return false;
	memcpy (p + dstlen, text, textlen);
	if (addnewline)
		p[dstlen + textlen++] = '\n';
	p[dstlen + textlen] = 0;
	*dst = p;
	return true;
}

// appends "// <command> <comment>\n", used to keep a comment whose line is gone
static qboolean Config_AppendCommentedLine (char **dst, const char *command, const char *comment)
{
	return Config_AppendText (dst, "// ", false) &&
		Config_AppendText (dst, command, false) &&
		(!*command || Config_AppendText (dst, " ", false)) &&
		Config_AppendText (dst, comment, true);
}

// cvar and alias names are case-sensitive, so only engine command names are folded
static void Config_MakeKey (char *out, size_t outsize, const char *type, const char *name)
{
	q_snprintf (out, outsize, "%s %s", type, name);
	if (!strcmp (type, "cmd"))
		q_strlwr (out);
}

static cfgcomment_t *Config_FindComment (const char *key)
{
	int i;
	for (i = 0; i < cfg_numcomments; i++)
		if (!strcmp (cfg_comments[i].key, key))
			return &cfg_comments[i];
	return NULL;
}

static cfgcomment_t *Config_FindCommentFor (const char *type, const char *name)
{
	char key[1024];
	if (!cfg_numcomments)
		return NULL;
	Config_MakeKey (key, sizeof (key), type, name);
	return Config_FindComment (key);
}

static cfgcomment_t *Config_AddComment (const char *key)
{
	cfgcomment_t *e = Config_FindComment (key);
	if (e)
		return e;
	if (cfg_numcomments == cfg_maxcomments)
	{
		int newmax;
		cfgcomment_t *p;

		if (cfg_maxcomments > INT_MAX / 2)
			return NULL;
		newmax = cfg_maxcomments ? cfg_maxcomments * 2 : 64;
		if ((size_t) newmax > SIZE_MAX / sizeof (*p))
			return NULL;
		p = (cfgcomment_t *) realloc (cfg_comments, newmax * sizeof (*p));
		if (!p)
			return NULL;
		cfg_comments = p;
		cfg_maxcomments = newmax;
	}
	e = &cfg_comments[cfg_numcomments];
	memset (e, 0, sizeof (*e));
	e->key = Config_StrDupLen (key, strlen (key));
	if (!e->key)
		return NULL;
	cfg_numcomments++;
	return e;
}

static void Config_FreeComments (void)
{
	int i;
	for (i = 0; i < cfg_numcomments; i++)
	{
		free (cfg_comments[i].key);
		free (cfg_comments[i].leading);
		free (cfg_comments[i].trailing);
		free (cfg_comments[i].command);
	}
	free (cfg_comments);
	free (cfg_orphans);
	free (cfg_tailcomments);
	cfg_comments = NULL;
	cfg_activeentry = NULL;
	cfg_orphans = NULL;
	cfg_tailcomments = NULL;
	cfg_numcomments = cfg_maxcomments = 0;
}

// Mirrors COM_ParseEx: within one command, "//" is a comment only where a
// token would start (so "http://a//b" or 90//x stay part of a word).
// Returns that "//", or NULL.
static char *Config_FindTokenComment (char *s, const char *end)
{
	while (s < end)
	{
		while (s < end && (unsigned char) *s <= ' ')
			s++;
		if (s >= end)
			return NULL;
		if (s[0] == '/' && s[1] == '/')
			return s;
		if (s[0] == '/' && s[1] == '*')
		{
			for (s += 2; s < end && !(s[0] == '*' && s[1] == '/'); s++)
				;
			if (s < end)
				s += 2;
			continue;
		}
		if (*s == '\"')
		{
			for (s++; s < end && *s != '\"'; s++)
				;
			if (s < end)
				s++;
			continue;
		}
		if (*s == '{' || *s == '}' || *s == '(' || *s == ')' || *s == '\'' || *s == ':')
		{
			s++;
			continue;
		}
		do
			s++;
		while (s < end && (unsigned char) *s > ' ' &&
			*s != '{' && *s != '}' && *s != '(' && *s != ')' && *s != '\'');
	}
	return NULL;
}

// Mirrors Cbuf_Execute's command split: ';' ends a command only with an even
// number of quotes so far and no "//" anywhere before it in that command.
// Returns where the next command starts (after the ';'), or NULL at the end.
static char *Config_NextCommandSplit (char *seg)
{
	int quotes = 0;
	qboolean slashes = false;
	char *p;

	for (p = seg; *p; p++)
	{
		if (*p == '\"')
			quotes++;
		if (p[0] == '/' && p[1] == '/')
			slashes = true;
		if (*p == ';' && !(quotes & 1) && !slashes)
			return p;
	}
	return NULL;
}

// Returns the "//" where the engine stops reading this line, or NULL.
static char *Config_FindTrailingComment (char *line)
{
	char *seg = line;

	for (;;)
	{
		char *split = Config_NextCommandSplit (seg);
		char *c = Config_FindTokenComment (seg, split ? split : seg + strlen (seg));
		if (c)
			return c;
		if (!split)
			return NULL;
		seg = split + 1;
	}
}

// comment lines that the engine writes itself and must not be preserved
static qboolean Config_IsEngineComment (const char *line)
{
	static const char verprefix[] = "// QSS-M ";
	static const char histprefix[] = "// history-seen ";
	size_t len = strlen (line);

	// borders, banner and section headings
	if (len == CONFIG_WIDTH && line[len - 2] == '/' && line[len - 1] == '/')
		return true;
	if (!strcmp (line, CFG_NOTE_KEEP) || !strcmp (line, CFG_NOTE_ORPHANED))
		return true;
	// "// <name>'s config (<date>)"
	if (strstr (line, "'s config (") && line[len - 1] == ')')
		return true;
	// "// QSS-M <version>"
	if (!strcmp (line, "// " ENGINE_NAME_AND_VER))
		return true;
	if (!strncmp (line, verprefix, sizeof (verprefix) - 1) && !strchr (line + sizeof (verprefix) - 1, ' '))
		return true;
	// "// history-seen <YYYY-MM-DD>" -- woods #cvarhistory
	if (!strncmp (line, histprefix, sizeof (histprefix) - 1) && !strchr (line + sizeof (histprefix) - 1, ' '))
		return true;
	return false;
}

// spells a key the way Key_WriteBindings does, so "space", "SPACE", "SEMICOLON"/";", etc. match
static const char *Config_CanonicalKeyName (const char *name)
{
	int keynum = Key_StringToKeynum (name);
	return (keynum >= 0) ? Key_KeynumToString (keynum) : name;
}

// builds the lookup key for a single config command; false if it has no command
static qboolean Config_ParseKey (const char *cmd, char *key, size_t keysize)
{
	char		cmdname[256];
	const char	*data;
	cvar_t		*var;

	data = COM_Parse (cmd);
	if (!data || !com_token[0])
		return false;
	q_strlcpy (cmdname, com_token, sizeof (cmdname));

	if (!q_strcasecmp (cmdname, "bind"))
	{
		data = COM_Parse (data);
		if (!data || !com_token[0])
			return false;
		Config_MakeKey (key, keysize, "bind", va ("0 %s", Config_CanonicalKeyName (com_token)));
	}
	else if (!q_strcasecmp (cmdname, "in_bind"))
	{
		int bindmap;
		data = COM_Parse (data);
		if (!data || !com_token[0])
			return false;
		bindmap = atoi (com_token);
		if (bindmap < 0 || bindmap >= MAX_BINDMAPS)
			bindmap = 0;
		data = COM_Parse (data);
		if (!data || !com_token[0])
			return false;
		Config_MakeKey (key, keysize, "bind", va ("%i %s", bindmap, Config_CanonicalKeyName (com_token)));
	}
	else if (!q_strcasecmp (cmdname, "alias"))
	{
		data = COM_Parse (data);
		if (!data || !com_token[0])
			return false;
		Config_MakeKey (key, keysize, "alias", com_token);
	}
	else if (!q_strcasecmp (cmdname, "seta") || !q_strcasecmp (cmdname, "set") || !q_strcasecmp (cmdname, "setfl"))
	{
		data = COM_Parse (data);
		if (!data || !com_token[0])
			return false;
		var = Cvar_FindVar (com_token);
		Config_MakeKey (key, keysize, "cvar", var ? var->name : com_token);
	}
	else
	{
		var = Cvar_FindVar (cmdname);
		Config_MakeKey (key, keysize, var ? "cvar" : "cmd", var ? var->name : cmdname);
	}

	return true;
}

typedef enum
{
	CFG_READ_OK,
	CFG_READ_MISSING,
	CFG_READ_FAILED
} cfgread_t;

// Reads the whole file for comment preservation or in-place write recovery.
static cfgread_t Config_ReadRaw (const char *path, char **outbuf, size_t *outlen)
{
	FILE	*f;
	qofs_t	len;
	char	*buf = NULL;
	qboolean ok = false;

	f = fopen (path, "rb");
	if (!f)
		return errno == ENOENT ? CFG_READ_MISSING : CFG_READ_FAILED;

	if (fseek (f, 0, SEEK_END) == 0 && (len = ftell (f)) >= 0 &&
		(uint64_t) len < SIZE_MAX && fseek (f, 0, SEEK_SET) == 0)
	{
		buf = (char *) malloc ((size_t) len + 1);
		ok = buf && fread (buf, 1, (size_t) len, f) == (size_t) len && !ferror (f);
	}
	if (fclose (f) != 0)
		ok = false;
	if (!ok)
	{
		free (buf);
		return CFG_READ_FAILED;
	}

	buf[len] = 0;
	*outbuf = buf;
	*outlen = (size_t) len;
	return CFG_READ_OK;
}

static cfgread_t Config_LoadComments (const char *path)
{
	size_t	size;
	char	*buf, *line, *next, *end, *p, *trailing;
	char	*pending = NULL;
	char	*cmd = NULL;
	char	key[1024];
	cfgread_t result;

	Config_FreeComments ();
	result = Config_ReadRaw (path, &buf, &size);
	if (result != CFG_READ_OK)
		return result;

	for (line = buf; line; line = next)
	{
		next = strchr (line, '\n');
		if (next)
			*next++ = 0;

		// strip trailing whitespace / CR
		end = line + strlen (line);
		while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;

		p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			continue; // blank lines don't break a comment's link to the next line

		if (p[0] == '/' && p[1] == '/')
		{
			if (!Config_IsEngineComment (p) && !Config_AppendText (&pending, line, true))
				goto failed;
			continue;
		}

		// command line, possibly with a trailing comment
		trailing = Config_FindTrailingComment (p);
		end = trailing ? trailing : p + strlen (p);
		while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
			end--;

		{
			char			*seg, *s, *segend, *lastcmd = NULL;
			char			segkey[1024], lastkey[1024];
			qboolean		havefirst = false, lastvalid = false;
			cfgcomment_t	*e;

			cmd = Config_StrDupLen (p, end - p);
			if (!cmd)
				goto failed;

			// a line can chain several commands with ';' -- comments above it
			// belong to the first command, a trailing comment to the last one
			for (seg = cmd; ; )
			{
				s = Config_NextCommandSplit (seg); // same split as Cbuf_Execute
				if (!s)
					s = seg + strlen (seg);
				{
					qboolean last = (*s == 0);
					*s = 0;

					while (*seg == ' ' || *seg == '\t')
						seg++;
					segend = seg + strlen (seg);
					while (segend > seg && (segend[-1] == ' ' || segend[-1] == '\t'))
						*--segend = 0;

					if (*seg)
					{
						if (Config_ParseKey (seg, segkey, sizeof (segkey)))
						{
							// a setting can appear more than once; the later line takes
							// effect, so demote any earlier trailing comment above it
							e = Config_FindComment (segkey);
							if (e && e->trailing)
							{
								if (!Config_AppendCommentedLine (&e->leading, e->command, e->trailing))
									goto failed;
								free (e->trailing);
								e->trailing = NULL;
							}
							if (!havefirst)
							{
								havefirst = true;
								q_strlcpy (key, segkey, sizeof (key));
							}
							q_strlcpy (lastkey, segkey, sizeof (lastkey));
							lastvalid = true;
						}
						else
							lastvalid = false;
						lastcmd = seg;
					}

					if (last)
						break;
					seg = s + 1;
				}
			}

			if (pending)
			{
				if (havefirst)
				{
					e = Config_AddComment (key);
					if (!e || !Config_AppendText (&e->leading, pending, false))
						goto failed;
				}
				else if (!Config_AppendText (&cfg_orphans, pending, false))
					goto failed;
				free (pending);
				pending = NULL;
			}

			if (trailing)
			{
				if (lastvalid)
				{
					e = Config_AddComment (lastkey);
					if (!e)
						goto failed;
					e->trailing = Config_StrDupLen (trailing, strlen (trailing));
					if (!e->trailing)
						goto failed;
					free (e->command);
					e->command = Config_StrDupLen (lastcmd, strlen (lastcmd));
					if (!e->command)
						goto failed;
				}
				else if (!Config_AppendCommentedLine (&cfg_orphans, lastcmd ? lastcmd : "", trailing))
					goto failed;
			}
			free (cmd);
			cmd = NULL;
		}
	}

	cfg_tailcomments = pending;
	free (buf);
	return CFG_READ_OK;

failed:
	free (cmd);
	free (pending);
	free (buf);
	Config_FreeComments ();
	return CFG_READ_FAILED;
}

// loads comments from the file about to be overwritten, or from config.cfg if it doesn't exist yet
static qboolean Config_LoadCommentsForWrite (const char *fullpath)
{
	char config_name[MAX_QPATH];
	cfgread_t result = Config_LoadComments (fullpath);

	if (result != CFG_READ_MISSING)
		return result == CFG_READ_OK;
	COM_ConfigFileEffectivePath ("config.cfg", config_name, sizeof (config_name));
	return Config_LoadComments (va ("%s/%s", com_gamedir, config_name)) != CFG_READ_FAILED;
}

/*
===============
Config_BeginEntry / Config_EndEntry -- woods #cfgcomments

Wrap every line written to the config:
  Config_BeginEntry (f, type, name); fprintf (f, "...");  // no newline
  Config_EndEntry (f, type, name);                         // writes the newline
type is "bind" (name "<bindmap> <key>"), "cvar", "alias" or "cmd".
===============
*/
void Config_BeginEntry (FILE *f, const char *type, const char *name)
{
	cfgcomment_t *e = Config_FindCommentFor (type, name);
	if (!e || e->used)
	{
		cfg_activeentry = NULL;
		return;
	}
	e->used = true;
	cfg_activeentry = e;
	if (e->leading)
		fputs (e->leading, f);
}

void Config_EndEntry (FILE *f, const char *type, const char *name)
{
	if (cfg_activeentry && cfg_activeentry->trailing)
		fprintf (f, " %s", cfg_activeentry->trailing);
	cfg_activeentry = NULL;
	fputc ('\n', f);
}

static qboolean Config_HasPreservedComments (void)
{
	int i;

	if (cfg_orphans || cfg_tailcomments)
		return true;
	for (i = 0; i < cfg_numcomments; i++)
		if (!cfg_comments[i].used)
			return true;
	return false;
}

static void Config_WritePreservedComments (FILE *f)
{
	int i;

	if (!Config_HasPreservedComments ())
		return;

	Config_PrintHeading (f, "P R E S E R V E D   C O M M E N T S");
	fprintf (f, "%s\n\n", CFG_NOTE_ORPHANED);
	for (i = 0; i < cfg_numcomments; i++)
	{
		cfgcomment_t *e = &cfg_comments[i];
		if (e->used)
			continue;
		if (e->leading)
			fputs (e->leading, f);
		if (e->trailing)
			fprintf (f, "// %s %s\n", e->command ? e->command : "", e->trailing);
	}
	if (cfg_orphans)
		fputs (cfg_orphans, f);
	if (cfg_tailcomments)
		fputs (cfg_tailcomments, f);
}

static void Config_WriteMiscCommands (FILE *f)
{
	Config_BeginEntry (f, "cmd", "vid_restart");
	fprintf (f, "vid_restart");
	Config_EndEntry (f, "cmd", "vid_restart");
	if (in_mlook.state & 1)
	{
		Config_BeginEntry (f, "cmd", "+mlook");
		fprintf (f, "+mlook");
		Config_EndEntry (f, "cmd", "+mlook");
	}
}

static void Config_PrintPreamble(FILE* f)
{
	extern cvar_t cl_name;

	// woods added time
	char str[24];
	time_t systime = time(0);
	struct tm loct = *localtime(&systime);
	strftime(str, 24, "%m-%d-%Y-%H:%M", &loct);

	Config_PrintBorder(f);
	Config_PrintBorder(f);
	Config_PrintLine(f, "", 3);
	Config_PrintLine(f, "", 3);
	Config_PrintLine(f, "Q S S M   C O N F I G U R A T I O N", 3);
	Config_PrintLine(f, "https://qssm.quakeone.com", 3);
	Config_PrintLine(f, "", 3);
	Config_PrintLine(f, "", 3);
	Config_PrintBorder(f);
	Config_PrintBorder(f);
	fprintf(f, "\n// %s's config (%s)\n", cl_name.string, str);
	fprintf(f, "// "ENGINE_NAME_AND_VER"\n");
	{
		const char *hist_latest = CvarHist_LatestDate (); // woods #cvarhistory
		if (hist_latest && *hist_latest)
			fprintf(f, "// history-seen %s\n", hist_latest);
	}
	fprintf(f, "%s\n", CFG_NOTE_KEEP); // woods #cfgcomments

}

/*
===============
Config_WriteContents -- woods #cfgcomments

Writes the whole config (key bindings, archived cvars, aliases, comments)
===============
*/
static void Config_WriteContents (FILE *f, qboolean preserved)
{
	int i;

	for (i = 0; i < cfg_numcomments; i++)
		cfg_comments[i].used = false;
	cfg_activeentry = NULL;

	//VID_SyncCvars (); //johnfitz -- write actual current mode to config file, in case cvars were messed with

	Config_PrintPreamble(f);

	if (cfg_save_aliases.value) // woods #serveralias
	{
		Config_PrintHeading(f, "A L I A S E S");
		Alias_WriteAliases(f);
	}
	Config_PrintHeading(f, "K E Y   B I N D I N G S"); // woods #configprint
	Key_WriteBindings (f);
	Config_PrintHeading(f, "V A R I A B L E S"); // woods #configprint
	Cvar_WriteVariables (f);

	Config_PrintHeading(f, "M I S C E L L A N E O U S"); // woods #configprint
	//johnfitz -- extra commands to preserve state
	Config_WriteMiscCommands(f);
	//johnfitz

	if (preserved)
		Config_WritePreservedComments(f);
}

/*
===============
Config_WriteFile -- woods #cfgcomments

exec loads a whole config into the command buffer at once (1<<18 bytes,
see Cbuf_Init) and drops the entire file if it doesn't fit, so kept
comments must never push the config past that. The file is written to a
unique exclusive temporary file next to the resolved target (preserving
symlinks and existing file permissions) and atomically replaces the target
only once complete. If it is too big, the preserved-comments section is
dropped first, then all comments.
===============
*/
#define CFG_MAX_COMMENTED_SIZE	(224 * 1024)	// leaves 32 KB headroom inside Cbuf_Init's 256 KB buffer

// Resolves a symlinked config path to its real destination so atomic
// replacement updates the target file instead of severing the symlink.
static qboolean Config_ResolveWriteTarget (const char *path, char *out, size_t outsize)
{
#ifdef _WIN32
	DWORD attrs;

	if (q_strlcpy (out, path, outsize) >= outsize)
		return false;

	attrs = GetFileAttributesA (path);
	if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
	{
		typedef DWORD (WINAPI *get_final_path_fn)(HANDLE, LPSTR, DWORD, DWORD);
		get_final_path_fn fn = (get_final_path_fn) GetProcAddress (
			GetModuleHandleA ("kernel32.dll"), "GetFinalPathNameByHandleA");
		if (fn)
		{
			HANDLE h = CreateFileA (path, 0,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
			if (h != INVALID_HANDLE_VALUE)
			{
				char resolved[MAX_OSPATH];
				DWORD len = fn (h, resolved, (DWORD) sizeof (resolved), 0);
				CloseHandle (h);
				if (len > 0 && len < sizeof (resolved))
				{
					if (!strncmp (resolved, "\\\\?\\UNC\\", 8))
					{
						if (q_snprintf (out, outsize, "\\\\%s", resolved + 8) >= (int) outsize)
							return false;
					}
					else if (!strncmp (resolved, "\\\\?\\", 4))
					{
						if (q_strlcpy (out, resolved + 4, outsize) >= outsize)
							return false;
					}
					else if (q_strlcpy (out, resolved, outsize) >= outsize)
						return false;
				}
			}
		}
	}
	return true;
#else
	char cur[MAX_OSPATH];
	int hop;

	if (q_strlcpy (cur, path, sizeof (cur)) >= sizeof (cur))
		return false;

	for (hop = 0; hop < 16; hop++)
	{
		struct stat lst;
		char linkbuf[MAX_OSPATH];
		char next[MAX_OSPATH];
		ssize_t len;

		if (lstat (cur, &lst) != 0)
		{
			if (errno == ENOENT)
				return q_strlcpy (out, cur, outsize) < outsize;
			return false;
		}
		if (!S_ISLNK (lst.st_mode))
			return q_strlcpy (out, cur, outsize) < outsize;

		// Existing target: let realpath resolve relative and multi-hop links
		{
			char *resolved = realpath (cur, NULL);
			if (resolved)
			{
				qboolean fits = (q_strlcpy (out, resolved, outsize) < outsize);
				free (resolved);
				return fits;
			}
		}

		// Dangling symlink: follow one hop so the link is preserved when created
		len = readlink (cur, linkbuf, sizeof (linkbuf) - 1);
		if (len <= 0)
			return false;
		linkbuf[len] = '\0';

		if (linkbuf[0] == '/')
		{
			if (q_strlcpy (next, linkbuf, sizeof (next)) >= sizeof (next))
				return false;
		}
		else
		{
			const char *slash = strrchr (cur, '/');
			int n;
			if (slash)
				n = q_snprintf (next, sizeof (next), "%.*s%s", (int)(slash - cur + 1), cur, linkbuf);
			else
				n = q_snprintf (next, sizeof (next), "%s", linkbuf);
			if (n < 0 || (size_t)n >= sizeof (next))
				return false;
		}
		q_strlcpy (cur, next, sizeof (cur));
	}
	return false; // symlink loop
#endif
}

// Flushes a finished file to disk so a crash right after the rename can't
// leave a truncated config behind.
static qboolean Config_SyncFile (FILE *f)
{
	if (fflush (f) != 0)
		return false;
#ifdef _WIN32
	return _commit (_fileno (f)) == 0;
#else
	return fsync (fileno (f)) == 0;
#endif
}

// What we know about the config being replaced, so the new file can carry
// the same access controls (or we can tell that it can't).
typedef struct
{
	qboolean		existed;
	unsigned int	mode;		// POSIX permission bits
	long			uid, gid;	// POSIX owner, -1 if unknown
} cfgorig_t;

#ifndef _WIN32
// Gives the temp file the original's ACL (or none, if the original had none:
// a default/inheritable ACL on the folder must not widen access). Returns
// false if the ACL state can't be reproduced, so the caller rewrites in place.
static qboolean Config_CopyACL (const char *target, int fd)
{
#if defined(__APPLE__)
	acl_t	src = acl_get_file (target, ACL_TYPE_EXTENDED);
	acl_t	cur = acl_get_fd_np (fd, ACL_TYPE_EXTENDED);
	qboolean ok = true;

	if (src)
		ok = (acl_set_fd_np (fd, src, ACL_TYPE_EXTENDED) == 0);
	else if (errno != ENOENT)
		ok = false; // couldn't read it: don't guess
	else if (cur)
	{
		acl_t empty = acl_init (0);
		ok = empty && acl_set_fd_np (fd, empty, ACL_TYPE_EXTENDED) == 0;
		if (empty)
			acl_free (empty);
	}
	if (src)
		acl_free (src);
	if (cur)
		acl_free (cur);
	return ok;
#elif defined(__linux__)
	static const char name[] = "system.posix_acl_access";
	char	buf[4096];
	ssize_t	len = getxattr (target, name, buf, sizeof (buf));

	if (len >= 0)
		return fsetxattr (fd, name, buf, (size_t) len, 0) == 0;
	if (errno != ENODATA && errno != ENOTSUP)
		return false; // couldn't read it (or too big): don't guess
	if (fgetxattr (fd, name, NULL, 0) >= 0)
		return fremovexattr (fd, name) == 0;
	return true;
#else
	(void) target;
	(void) fd;
	return true;
#endif
}
#endif

// Creates a unique temporary file exclusively (O_EXCL) next to target,
// starting private (0600 on POSIX). For an existing config it reproduces
// the owner, group, mode and ACL; if any of those can't be matched exactly
// (or the folder isn't writable) it returns NULL with *need_inplace set,
// because a rename would change who can read the file.
static FILE *Config_OpenTempFile (const char *target, char *tmppath, size_t tmpsize,
	const cfgorig_t *orig, qboolean *need_inplace)
{
	static unsigned long counter = 0;
	unsigned long pid = Sys_GetProcessId ();
	unsigned long now = (unsigned long) time (NULL);
	int attempt;

	*need_inplace = false;
	for (attempt = 0; attempt < 64; attempt++)
	{
		int fd;
		FILE *f;

		if (q_snprintf (tmppath, tmpsize, "%s.tmp-%lu-%lx-%lu",
			target, pid, now, counter++) >= (int) tmpsize)
			return NULL;

#ifdef _WIN32
		fd = _open (tmppath, _O_CREAT | _O_EXCL | _O_WRONLY | _O_TEXT, _S_IREAD | _S_IWRITE);
#else
		fd = open (tmppath, O_CREAT | O_EXCL | O_WRONLY, 0600);
#endif
		if (fd < 0)
		{
			if (errno == EEXIST)
				continue;
			// The folder may be read-only while the config itself is
			// writable (the old fopen-in-place path handled that).
			if (orig->existed && (errno == EACCES || errno == EPERM || errno == EROFS))
				*need_inplace = true;
			return NULL;
		}

#ifndef _WIN32
		// On Windows, ReplaceFileA carries the original's ACL and attributes.
		if (orig->existed)
		{
			struct stat st;
			qboolean match;

			if (fchown (fd, (uid_t) orig->uid, (gid_t) orig->gid) != 0)
				(void) (fchown (fd, (uid_t) -1, (gid_t) orig->gid) == 0);
			match = Config_CopyACL (target, fd);
			if (match && fchmod (fd, (mode_t) (orig->mode & 0777)) != 0)
				match = false;
			if (match && (fstat (fd, &st) != 0 ||
				(long) st.st_uid != orig->uid || (long) st.st_gid != orig->gid ||
				(unsigned int) (st.st_mode & 0777) != (orig->mode & 0777)))
				match = false;
			if (!match)
			{
				close (fd);
				remove (tmppath);
				*need_inplace = true;
				return NULL;
			}
		}
#endif

#ifdef _WIN32
		f = _fdopen (fd, "w");
#else
		f = fdopen (fd, "w");
#endif
		if (!f)
		{
#ifdef _WIN32
			_close (fd);
#else
			close (fd);
#endif
			remove (tmppath);
			return NULL;
		}
		return f;
	}
	return NULL;
}

typedef enum
{
	CFG_REPLACE_OK,
	CFG_REPLACE_FAILED,		// target left as it was (or recovered)
	CFG_REPLACE_INPLACE		// can't replace atomically here; rewrite in place
} cfgreplace_t;

static qboolean Config_FileExists (const char *path)
{
#ifdef _WIN32
	return GetFileAttributesA (path) != INVALID_FILE_ATTRIBUTES;
#else
	struct stat st;
	return lstat (path, &st) == 0;
#endif
}

// Replaces target with tmppath without ever removing target first. The temp
// file is only deleted once target is known to still exist, so a failure can
// never leave the user with neither the old config nor the new one.
static cfgreplace_t Config_ReplaceFile (const char *tmppath, const char *target, qboolean existed)
{
#ifdef _WIN32
	if (existed)
	{
		char	backup[MAX_OSPATH + 64];
		DWORD	err;

		// With a backup name, every ReplaceFileA failure leaves the original
		// either untouched or under that name (with NULL, ERROR_UNABLE_TO_
		// MOVE_REPLACEMENT deletes it).
		if (q_snprintf (backup, sizeof (backup), "%s.bak-%lu-%lx",
			target, Sys_GetProcessId (), (unsigned long) time (NULL)) >= (int) sizeof (backup))
		{
			remove (tmppath);
			return CFG_REPLACE_FAILED;
		}
		DeleteFileA (backup);

		if (ReplaceFileA (target, tmppath, backup, REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL))
		{
			DeleteFileA (backup);
			return CFG_REPLACE_OK;
		}
		err = GetLastError ();

		if (Config_FileExists (target))
		{
			// Original (or, rarely, the new file) is in place: safe to clean up
			remove (tmppath);
			if (Config_FileExists (backup))
				Con_Warning ("Kept a copy of the previous config at %s\n", backup);
			if (err == ERROR_NOT_SUPPORTED || err == ERROR_CALL_NOT_IMPLEMENTED ||
				err == ERROR_INVALID_FUNCTION)
				return CFG_REPLACE_INPLACE; // e.g. some network shares / FAT
			return CFG_REPLACE_FAILED;
		}

		// ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: the original now lives under the
		// backup name. Put the new config in place, or else restore the old.
		if (MoveFileExA (tmppath, target, MOVEFILE_WRITE_THROUGH))
		{
			DeleteFileA (backup);
			return CFG_REPLACE_OK;
		}
		if (Config_FileExists (backup) && MoveFileExA (backup, target, MOVEFILE_WRITE_THROUGH))
		{
			remove (tmppath);
			return CFG_REPLACE_FAILED;
		}
		Con_Warning ("Couldn't put %s back; the previous config is at %s and the new one at %s\n",
			target, Config_FileExists (backup) ? backup : "(missing)", tmppath);
		return CFG_REPLACE_FAILED;
	}
	if (MoveFileExA (tmppath, target, MOVEFILE_WRITE_THROUGH))
		return CFG_REPLACE_OK;
	remove (tmppath);
	return CFG_REPLACE_FAILED;
#else
	(void) existed;
	if (rename (tmppath, target) == 0)
		return CFG_REPLACE_OK;
	// rename(2) is atomic: on failure target is unchanged
	remove (tmppath);
	return CFG_REPLACE_FAILED;
#endif
}

// Puts the recovery copy back after a failed in-place rewrite.
static qboolean Config_RestoreRaw (const char *path, const char *data, size_t len)
{
	FILE	*f = fopen (path, "wb");
	qboolean ok;

	if (!f)
		return false;
	ok = (len == 0 || fwrite (data, 1, len, f) == len) && Config_SyncFile (f);
	if (fclose (f) != 0)
		ok = false;
	return ok;
}

static qboolean Config_WriteFile (const char *path)
{
	char		target[MAX_OSPATH];
	char		tmppath[MAX_OSPATH + 64];
	FILE		*f;
	long		size;
	qboolean	ok, preserved = true;
	qboolean	inplace = false, need_inplace;
	char		*original = NULL;	// recovery copy, in-place mode only
	size_t		originallen = 0;
	cfgorig_t	orig;
	cfgreplace_t res;

	orig.existed = false;
	orig.mode = 0600;
	orig.uid = orig.gid = -1;

	if (!Config_ResolveWriteTarget (path, target, sizeof (target)))
	{
		Config_FreeComments ();
		return false;
	}

#ifdef _WIN32
	{
		DWORD attrs = GetFileAttributesA (target);
		if (attrs != INVALID_FILE_ATTRIBUTES)
		{
			if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY))
			{
				Config_FreeComments ();
				return false;
			}
			orig.existed = true;
		}
	}
#else
	{
		struct stat st;
		if (stat (target, &st) == 0)
		{
			if (S_ISDIR (st.st_mode) || access (target, W_OK) != 0)
			{
				Config_FreeComments ();
				return false;
			}
			orig.existed = true;
			orig.mode = (unsigned int) (st.st_mode & 0777);
			orig.uid = (long) st.st_uid;
			orig.gid = (long) st.st_gid;
		}
		else if (errno != ENOENT)
		{
			Config_FreeComments ();
			return false;
		}
	}
#endif

	for (;;)
	{
		f = NULL;
		if (!inplace)
		{
			f = Config_OpenTempFile (target, tmppath, sizeof (tmppath), &orig, &need_inplace);
			if (!f && need_inplace)
				inplace = true;
		}
		if (inplace && !original)
		{
			// The in-place rewrite truncates the config, so keep its bytes
			// to put back if the write fails (disk full, I/O error...).
			if (Config_ReadRaw (target, &original, &originallen) != CFG_READ_OK)
			{
				Config_FreeComments ();
				return false;
			}
		}
		if (inplace)
			f = fopen (target, "w");
		if (!f)
		{
			free (original);
			Config_FreeComments ();
			return false;
		}
		Config_WriteContents (f, preserved);
		size = ftell (f);
		ok = !ferror (f) && size >= 0 && Config_SyncFile (f);
		if (fclose (f) != 0)
			ok = false;
		if (!ok)
		{
			if (inplace)
			{
				if (!Config_RestoreRaw (target, original, originallen))
					Con_Warning ("Couldn't restore %s after a failed save; it may be incomplete.\n", target);
			}
			else
				remove (tmppath);
			free (original);
			Config_FreeComments ();
			return false;
		}

		if (size > CFG_MAX_COMMENTED_SIZE && (cfg_numcomments || cfg_orphans || cfg_tailcomments))
		{
			if (!inplace)
				remove (tmppath);
			if (preserved && Config_HasPreservedComments ())
			{
				preserved = false;
				free (cfg_orphans);
				cfg_orphans = NULL;
				free (cfg_tailcomments);
				cfg_tailcomments = NULL;
				Con_Warning ("%s is too large; not keeping its preserved-comments section.\n", COM_SkipPath (path));
			}
			else
			{
				Config_FreeComments ();
				Con_Warning ("%s is too large; not keeping its comments.\n", COM_SkipPath (path));
			}
			continue;
		}

		if (inplace)
			break; // already written where it belongs

		res = Config_ReplaceFile (tmppath, target, orig.existed);
		if (res == CFG_REPLACE_INPLACE)
		{
			inplace = true; // ReplaceFileA unsupported here: write it in place
			continue;
		}
		free (original);
		Config_FreeComments ();
		return res == CFG_REPLACE_OK;
	}

	free (original);
	Config_FreeComments ();
	return true;
}

/*
===============
Host_WriteConfigurationToFile - woods - ironwail #writecfg

Writes key bindings and archived cvars to specified file
===============
*/
void Host_WriteConfigurationToFile (const char* name)
{
	char	write_name[MAX_QPATH];
	char	config_dir[MAX_OSPATH];
	char	fullpath[MAX_OSPATH];

// dedicated servers initialize the host but don't parse and set the
// config.cfg cvars
	if (host_initialized && !isDedicated && !host_parms->errstate)
	{
		COM_ConfigFileEffectivePath(name, write_name, sizeof(write_name));
		if (!q_strncasecmp(write_name, "configs/", 8))
		{
			q_snprintf(config_dir, sizeof(config_dir), "%s/configs", com_gamedir);
			Sys_mkdir(config_dir);
		}

		q_snprintf(fullpath, sizeof(fullpath), "%s/%s", com_gamedir, write_name);
		if (!Config_LoadCommentsForWrite(fullpath) || !Config_WriteFile(fullpath))
		{
			Con_Printf ("Couldn't write %s.\n", write_name);
			return;
		}

		Cvar_MarkArchiveSaved();

		Con_SafePrintf("Wrote ");
		Con_LinkPrintf(fullpath, "%s", write_name);
		Con_SafePrintf(".\n");
	}
}

/*
===============
Host_WriteConfiguration  - woods - ironwail #writecfg

Writes key bindings and archived cvars to engine config file
===============
*/
void Host_WriteConfiguration(void)
{
	Host_WriteConfigurationToFile("config.cfg");
}

/*
=======================
Host_WriteConfig_f  - woods - ironwail #writecfg
======================
*/
void Host_WriteConfig_f(void)
{
	char filename[MAX_QPATH];
	// woods #remotecmd -- configs can hold seta'd credentials, and a server
	// could aim the write at data/, where its CSQC can read the file back
	if (Cmd_IsUntrusted ())
	{
		Con_Printf ("writeconfig: blocked a command from the server\n");
		return;
	}
	q_strlcpy(filename, Cmd_Argc() >= 2 ? Cmd_Argv(1) : "config.cfg", sizeof(filename));
	COM_AddExtension(filename, ".cfg", sizeof(filename));
	Host_WriteConfigurationToFile(filename);
}

/*
===============
Host_BackupConfiguration // woods #cfgbackup
===============
*/
void Host_BackupConfiguration(void)
{
	char	name[MAX_OSPATH];
	char	config_name[MAX_QPATH];
	char	backup_path[MAX_OSPATH];
	
	char str[24];
	time_t systime = time(0);
	struct tm loct = *localtime(&systime);

	CfgHistory_Stop (); // woods #cfghistory -- it may be reading the backup this replaces

	// dedicated servers initialize the host but don't parse and set the
	// config.cfg cvars
	if (host_initialized && !isDedicated && !host_parms->errstate)
	{	
		cfgread_t result;

		strftime(str, 24, "config-%m-%d-%Y", &loct);
		
		q_snprintf(name, sizeof(name), "%s/id1", com_basedir); //  make an id1 folder if it doesnt exist already #smartafk
		Sys_mkdir(name);

		COM_ConfigFileEffectivePath("config.cfg", config_name, sizeof(config_name));
		result = Config_LoadComments(va("%s/%s", com_gamedir, config_name));
		if (result == CFG_READ_OK)
		{
			q_snprintf(name, sizeof(name), "%s/backups", com_gamedir); //  create backups folder if not there
			Sys_mkdir(name);
		}
		
		q_snprintf(backup_path, sizeof(backup_path), "%s/backups/%s.cfg", com_gamedir, str);
		if (result == CFG_READ_FAILED || !Config_WriteFile(backup_path))
			Con_Printf("Couldn't write backup config.cfg.\n");
	}
}

/*
=================
SV_ClientPrintf

Sends text across to be displayed
FIXME: make this just a stuffed echo?
=================
*/
void SV_ClientPrintf (const char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];

	va_start (argptr,fmt);
	q_vsnprintf (string, sizeof(string), fmt,argptr);
	va_end (argptr);

	MSG_WriteByte (&host_client->message, svc_print);
	MSG_WriteString (&host_client->message, string);
}

/*
=================
SV_BroadcastPrintf

Sends text to all active clients
=================
*/
void SV_BroadcastPrintf (const char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];
	int			i;

	va_start (argptr,fmt);
	q_vsnprintf (string, sizeof(string), fmt, argptr);
	va_end (argptr);

	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && svs.clients[i].spawned)
		{
			MSG_WriteByte (&svs.clients[i].message, svc_print);
			MSG_WriteString (&svs.clients[i].message, string);
		}
	}
}

/*
=================
Host_ClientCommands

Send text over to the client to be executed
=================
*/
void Host_ClientCommands (const char *fmt, ...)
{
	va_list		argptr;
	char		string[1024];

	va_start (argptr,fmt);
	q_vsnprintf (string, sizeof(string), fmt, argptr);
	va_end (argptr);

	MSG_WriteByte (&host_client->message, svc_stufftext);
	MSG_WriteString (&host_client->message, string);
}

/*
=====================
SV_DropClient

Called when the player is getting totally kicked off the host
if (crash = true), don't bother sending signofs
=====================
*/
void SV_DropClient (qboolean crash)
{
	int		saveSelf;
	int		i;
	int		client_index;
	client_t *client;

	client_index = (int)(host_client - svs.clients);
	Host_Modvote_RemoveClientVote(client_index);

	if (!crash)
	{
		// send any final messages (don't check for errors)
		if (NET_CanSendMessage (host_client->netconnection))
		{
			MSG_WriteByte (&host_client->message, svc_disconnect);
			NET_SendMessage (host_client->netconnection, &host_client->message);
		}

		if (host_client->edict && host_client->spawned)
		{
		// call the prog function for removing a client
		// this will set the body to a dead frame, among other things
			qcvm_t *oldvm = qcvm;
			PR_SwitchQCVM(NULL);
			PR_SwitchQCVM(&sv.qcvm);
			saveSelf = pr_global_struct->self;
			pr_global_struct->self = EDICT_TO_PROG(host_client->edict);
			PR_ExecuteProgram (pr_global_struct->ClientDisconnect);
			pr_global_struct->self = saveSelf;
			PR_SwitchQCVM(NULL);
			PR_SwitchQCVM(oldvm);
		}

		Sys_Printf ("Client %s removed\n",host_client->name);
	}

// break the net connection
	NET_Close (host_client->netconnection);
	host_client->netconnection = NULL;

	SV_ClearClientSignonMessages (host_client);
	SVFTE_DestroyFrames(host_client);	//release any delta state

// free the client (the body stays around)
	host_client->active = false;
	host_client->name[0] = 0;
	host_client->desired_name[0] = 0; // woods #dupnames - clear preferred name
	if (sv.active)
		SV_ReapplyPreferredNames(host_client); // woods #dupnames - let others reclaim names
	host_client->old_frags = -999999;
	net_activeconnections--;

	if (host_client->download.file)
		fclose(host_client->download.file);
	memset(&host_client->download, 0, sizeof(host_client->download));

// send notification to all clients
	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (!client->knowntoqc)
			continue;
		if ((host_client->protocol_pext1 & PEXT1_CSQC) || (host_client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
		{
			MSG_WriteByte (&client->message, svc_stufftext);
			MSG_WriteString (&client->message, va("//fui %u \"\"\n", (unsigned)(host_client - svs.clients)));
		}
		
		{
			MSG_WriteByte (&client->message, svc_updatename);
			MSG_WriteByte (&client->message, host_client - svs.clients);
			MSG_WriteString (&client->message, "");
			MSG_WriteByte (&client->message, svc_updatecolors);
			MSG_WriteByte (&client->message, host_client - svs.clients);
			MSG_WriteByte (&client->message, 0);
		}
		MSG_WriteByte (&client->message, svc_updatefrags);
		MSG_WriteByte (&client->message, host_client - svs.clients);
		MSG_WriteShort (&client->message, 0);
	}
}

/*
==================
Host_ShutdownServer

This only happens at the end of a game, not between levels
==================
*/
void Host_ShutdownServer(qboolean crash)
{
	int		i;
	int		count;
	sizebuf_t	buf;
	byte		message[4];
	double	start;

	if (!sv.active)
		return;

	sv.active = false;

// stop all client sounds immediately
	if (cls.state == ca_connected)
		CL_Disconnect ();

// flush any pending messages - like the score!!!
	SV_MinPing_ResetAll ();	// don't hold the acks we're about to wait for
	start = Sys_DoubleTime();
	do
	{
		count = 0;
		NET_GetServerMessages(NULL);	//read packets to make sure we're receiving their acks. we're going to drop them all so we don't actually care to read the data, just the acks so we can flush our outgoing properly.
		for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
		{
			if (host_client->active && SV_ClientHasPendingReliable (host_client) && host_client->netconnection)
			{
				if (NET_CanSendMessage (host_client->netconnection))	//also sends pending data too.
					SV_SendClientReliable (host_client, NULL);
				if (SV_ClientHasPendingReliable (host_client))
					count++;
			}
		}
		if (!count)
			break;
		if ((Sys_DoubleTime() - start) > 1.5)
			break;
		SDL_DelayNS (1000000);
	}
	while (count);

// make sure all the clients know we're disconnecting
	buf.data = message;
	buf.maxsize = 4;
	buf.cursize = 0;
	MSG_WriteByte(&buf, svc_disconnect);
	count = NET_SendToAll(&buf, 2.0);
	if (count)
		Con_Printf("Host_ShutdownServer: disconnect message undelivered to %u clients\n", count);

	PR_SwitchQCVM(&sv.qcvm);
	for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
		if (host_client->active)
			SV_DropClient(crash);
	
	qcvm->worldmodel = NULL;
	PR_SwitchQCVM(NULL);

//
// clear structures
//
//	memset (&sv, 0, sizeof(sv)); // ServerSpawn already do this by Host_ClearMemory
	memset (svs.clients, 0, svs.maxclientslimit*sizeof(client_t));
}


/*
================
Host_ClearMemory

This clears all the memory used by both the client and server, but does
not reinitialize anything.
================
*/
void Host_ClearMemory (void)
{
	extern edict_t *bbox_focus;
	extern void SCR_ClearShowFieldsTracks(void);
	int i;

	CL_AsyncDownload_Cancel();
	Host_WaitForSaveThread();

	if (cl.qcvm.extfuncs.CSQC_Shutdown)
	{
		PR_SwitchQCVM(&cl.qcvm);
		PR_ExecuteProgram(qcvm->extfuncs.CSQC_Shutdown);
		qcvm->extfuncs.CSQC_Shutdown = 0;
		PR_SwitchQCVM(NULL);
	}

	bbox_focus = NULL;
	SCR_ClearShowFieldsTracks();

	Con_DPrintf ("Clearing memory\n");
	D_FlushCaches ();
	Mod_ClearAll ();
	Sky_NewMapClear(); // keeps the loaded skybox for reuse; full purge happens on game change
	S_ClearPrecache ();
	// woods -- CL_FreeState walks cl.entities and the static entities to
	// delink particle trailstates; both live on the hunk, so it must run
	// before the hunk is released (Memcheck caught the stale reads)
	CL_FreeState();
/* host_hunklevel MUST be set at this point */
	Hunk_FreeToLowMark (host_hunklevel);
	cls.signon = 0;
	PR_ClearProgs(&sv.qcvm);
	free(sv.static_entities);	//spike -- this is dynamic too, now
	free(sv.ambientsounds);
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
		free (sv.lightstylecopies[i]);
	for (i = 0; i < MAX_MODELS; i++)
		free (sv.modelprecachecopies[i]);
	for (i = 0; i < MAX_SOUNDS; i++)
		free (sv.soundprecachecopies[i]);
	memset (&sv, 0, sizeof(sv));
	R_InvalidateServerLightstyles ();
}


//==============================================================================
//
// Host Frame
//
//==============================================================================

/*
===================
Host_FrameInterval

Share the FPS cap between the frame filter and the client wait.
===================
*/


/* Message-only signon steps send replies outside the normal tick, so allow
 * them only while no other client is in game to receive extra updates. */
static qboolean Host_SignonStepsAllowed (void)
{
	int i;
	client_t *c;

	for (i = 0, c = svs.clients; i < svs.maxclients; i++, c++)
		if (c->active && c->spawned)
			return false;
	return true;
}

/* A local client signing on only waits on its own server, so its first two
 * seconds run without the FPS cap or sleeps and with the screen held (see
 * SCR_UpdateScreen). A signon that takes longer, e.g. waiting on a download,
 * goes back to normal frames instead of spinning. */
#define HOST_LOCAL_SIGNON_WINDOW	2.0
static double host_local_signon_start;

qboolean Host_LocalSignon (void)
{
	if (!sv.active || cls.state != ca_connected || cls.signon >= SIGNONS || cls.demoplayback)
	{
		host_local_signon_start = 0;
		return false;
	}
	if (!host_local_signon_start)
		host_local_signon_start = realtime;
	return realtime - host_local_signon_start < HOST_LOCAL_SIGNON_WINDOW;
}

/*
===================
Host_IdleFrameInterval -- #idlefps

Minimum frame interval while nobody is playing: the window has no keyboard
focus, is minimized or fully covered, the game is paused, or a focused window
has been left untouched for a while while disconnected, paused or in a menu
(including a menu over a live game). Returns 0 when the cap
does not apply. Hosting a multiplayer game, signing on (which carries content
downloads) and timedemos always run at full rate, since slowing the loop there
slows the server tick or the download for everyone involved.
===================
*/
#define HOST_IDLE_INPUT_TIMEOUT	10.0	// seconds without input before a focused window counts as idle
#define HOST_IDLE_MINIMIZED_FPS	20.f	// nothing is drawn while minimized or covered, so go lower still

extern qboolean listening; // woods #listens

double Host_IdleFrameInterval (void)
{
	float fps;
	qboolean minimized, idle;

	if (cl_idlefps.value <= 0 || isDedicated || cls.timedemo)
		return 0;
	if (listening || (sv.active && svs.maxclients > 1))
		return 0;
	if (cls.state == ca_connected && cls.signon < SIGNONS)
		return 0;
	if (CL_DemoSeekActive ())
		return 0;

	minimized = VID_IsMinimized () || VID_IsOccluded ();
	idle = minimized || !VID_HasInputFocus () || (cl.paused && !Pong_Enabled ());
	if (!idle && (cls.state == ca_disconnected || cl.paused || key_dest == key_menu) && !cls.demoplayback)
		idle = realtime - CL_LastUserInputTime () >= HOST_IDLE_INPUT_TIMEOUT;
	if (!idle)
		return 0;

	fps = CLAMP (10.f, cl_idlefps.value, 1000.f);
	if (minimized)
		fps = q_min (fps, HOST_IDLE_MINIMIZED_FPS);
	return 1.0 / fps;
}

static double Host_FrameInterval (void)
{
	double interval = 0, idle;

	if (Host_LocalSignon ())
		return 0;
	idle = Host_IdleFrameInterval ();
	if ((host_maxfps.value>0 || cls.state == ca_disconnected) && !cls.timedemo)
	{
		float maxfps;
		if (cls.state == ca_disconnected)
		{
			maxfps = vid.refreshrate ? vid.refreshrate : 60.f;
			if (host_maxfps.value>0)
				maxfps = q_min (maxfps, host_maxfps.value);
			maxfps = CLAMP (10.f, maxfps, 5000.0); // woods higher max
		}
		else
		{
			maxfps = CLAMP (10.f, host_maxfps.value, 5000.0); // woods higher max
		}

		interval = 1.0 / maxfps;
	}
	return q_max (interval, idle);
}

static qboolean Host_RemoteNetWakeupActive (void)
{
	return cl_lowlatency.value > 0 && !sv.active && !isDedicated &&
		cls.state == ca_connected && cls.signon == SIGNONS &&
		!cls.demoplayback && !cls.timedemo &&
		host_netinterval > 0.f && !Host_IdleFrameInterval ();
}

static qboolean Host_RemoteSignonFastWait (void)
{
	return cl_lowlatency.value > 0 && !sv.active && !isDedicated &&
		cls.state == ca_connected && cls.signon < SIGNONS &&
		!cls.demoplayback && !cls.timedemo;
}

/* elapsed is wall time since the main loop sampled the current realtime.
 * Include time accumulated by rejected frames, plus work done this iteration,
 * so rendering/vsync and scheduler oversleeps don't add another full interval. */
void Host_Throttle (double elapsed)
{
	double interval = Host_FrameInterval ();
	double remaining;
	qboolean remote_wakeup = Host_RemoteNetWakeupActive ();
	qboolean remote_signon = Host_RemoteSignonFastWait ();

	if (Host_LocalSignon ())
		return;
	if (interval <= 0)
	{
		double next_lag = CL_NextLagMoveTime ();
		double lag_rem = (next_lag >= 0.0) ? (next_lag - Sys_DoubleTime ()) : -1.0;
		if (next_lag >= 0.0 && lag_rem <= 0.0)
			return;
		if (remote_wakeup)
		{
			double net_rem = host_netinterval - (host_net_accumtime + elapsed);
			if (next_lag >= 0.0 && lag_rem < net_rem)
				net_rem = lag_rem;
			if (net_rem > 0)
				SDL_DelayPrecise ((Uint64)ceil (q_min (0.001, net_rem) * 1000000000.0));
			return;
		}
		if (next_lag >= 0.0 && lag_rem < 0.001)
			SDL_DelayPrecise ((Uint64)ceil (lag_rem * 1000000000.0));
		else
			SDL_Delay (1); // retain the uncapped client's sys_throttle behavior
		return;
	}

	remaining = interval - (realtime - oldrealtime + elapsed);
	if (remote_wakeup)
	{
		double net_rem = host_netinterval - (host_net_accumtime + elapsed);
		if (net_rem < remaining)
			remaining = net_rem;
	}
	// Wake up on time for the oldest queued synthetic-lag move.
	{
		double next_lag = CL_NextLagMoveTime ();
		if (next_lag >= 0.0)
		{
			double lag_rem = next_lag - Sys_DoubleTime ();
			if (lag_rem <= 0.0)
				return;
			if (lag_rem < remaining)
				remaining = lag_rem;
		}
	}
	if (NET_PortPingProbe_IsPairing ())
		remaining = q_min (remaining, 0.001);
	if (remaining > 0)
	{
		if ((remote_wakeup || remote_signon) && remaining > 0.00035 && host_early_wake_streak < 8)
		{
			double wait_deadline = Sys_DoubleTime () + remaining;
			void *net_event = NET_QSocketGetReadEvent (cls.netcon);
			if (NET_QSocketHasPendingRead (cls.netcon))
			{
				host_last_wait_wake = SYS_WAIT_EVENT;
				host_early_wake_streak++;
				return;
			}
			if (remote_wakeup && Sys_HasPendingActionInput ())
			{
				host_last_wait_wake = SYS_WAIT_INPUT;
				host_early_wake_streak++;
				return;
			}
			{
				double wait_slice = remaining > 0.0005 ? (remaining - 0.00025) : remaining;
				int wake = Sys_WaitForInputOrEvent (wait_slice, net_event);
				if (wake > 0)
				{
					if (wake & SYS_WAIT_EVENT)
						NET_QSocketResetReadEvent ();
					host_last_wait_wake = wake;
					host_early_wake_streak++;
					return;
				}
				if (wake == 0)
				{
					double tail = wait_deadline - Sys_DoubleTime ();
					if (tail > 0.0)
						SDL_DelayPrecise ((Uint64)ceil (tail * 1000000000.0));
					return;
				}
			}
		}
		SDL_DelayPrecise ((Uint64)ceil (remaining * 1000000000.0));
	}
}

/* Returns false if the time is too short to run a frame. */
qboolean Host_FilterTime (double time)
{
	double	interval;

	realtime += time;
	// QSSM_Main already waited out sys_ticrate on a dedicated server. A second limit
	// here would skip every other tick of any faster rate. It is only needed when
	// sys_ticrate is 0 or less, which never waits.
	if (isDedicated)
		interval = sys_ticrate.value > 0 ? 0 : 1.0/72;
	else
		interval = Host_FrameInterval ();
	if (host_framecount > 0 && realtime - oldrealtime < interval)
		return false;

	host_frametime = realtime - oldrealtime;
	oldrealtime = realtime;
	if (isDedicated)
		host_frametime = CLAMP (0.0001, host_frametime, 0.2);

	//johnfitz -- host_timescale is more intuitive than host_framerate
	if (host_timescale.value > 0)
		host_frametime *= host_timescale.value;
	//johnfitz
	else if (host_framerate.value > 0)
		host_frametime = host_framerate.value;
	else if (host_maxfps.value > 0 && !isDedicated)// don't allow really long or short frames
		host_frametime = CLAMP (0.0001, host_frametime, 0.1); //johnfitz -- use CLAMP

	return true;
}

/*
===================
Host_GetConsoleCommands

Add them exactly as if they had been typed at the console
===================
*/
void Host_GetConsoleCommands (void)
{
	const char	*cmd;

	if (!isDedicated)
		return;	// no stdin necessary in graphical mode

	while (1)
	{
		cmd = Sys_ConsoleInput ();
		if (!cmd)
			break;
		Cbuf_AddText (cmd);
		Cbuf_AddText ("\n");
	}
}

/*
==================
Host_CheckAutosave
==================
*/
static void Host_CheckAutosave (void)
{
	float	health_change, speed, elapsed, interval, score;

	interval = fabsf(sv_autosave_interval.value);
	if (!sv_autosave.value || interval <= 0.f || svs.maxclients != 1 || !svs.clients ||
		!svs.clients[0].active || !svs.clients[0].spawned || !sv_player || sv_player->free ||
		sv_player->v.health <= 0.f || cl.intermission)
		return;

	// woods -- don't autosave on deathmatch maps (no monsters/secrets, or known CTF maps);
	// same singleplayer-content test the solo scoreboard uses to show skill/kills/secrets
	if (!Host_MapHasLevelStats (cl.mapname, cl.stats[STAT_TOTALMONSTERS], cl.stats[STAT_TOTALSECRETS]))
		return;

	if (sv.nomonsters)
	{
		if (!sv.autosave.nomonsters_warned)
		{
			Con_Printf ("Can't save when using \"nomonsters\".\n");
			sv.autosave.nomonsters_warned = true;
		}
		return;
	}

	if (cls.signon == SIGNONS)
	{
		if (pr_global_struct->found_secrets != sv.autosave.prev_secrets)
		{
			sv.autosave.prev_secrets = pr_global_struct->found_secrets;
			sv.autosave.secret_boost = 1.f;
		}
		else
			sv.autosave.secret_boost = q_max (0.f, sv.autosave.secret_boost - host_frametime / 1.5f);
	}

	if (!sv.autosave.prev_health)
		sv.autosave.prev_health = sv_player->v.health;
	health_change = sv_player->v.health - sv.autosave.prev_health;
	if (health_change < 0.f)
		if (health_change < -3.f || sv_player->v.health < 100.f || sv_player->v.watertype == CONTENTS_SLIME || sv_player->v.watertype == CONTENTS_LAVA)
			sv.autosave.hurt_time = qcvm->time;
	sv.autosave.prev_health = sv_player->v.health;

	if (sv_player->v.button0)
		sv.autosave.shoot_time = qcvm->time;

	if (sv_player->v.movetype == MOVETYPE_NOCLIP || (int)sv_player->v.flags & (FL_GODMODE|FL_NOTARGET))
	{
		sv.autosave.cheat += host_frametime;
		return;
	}

	if (qcvm->time - sv.autosave.hurt_time < 3.f)
		return;

	if (qcvm->time - sv.autosave.shoot_time < 3.f)
		return;

	speed = VectorLength (sv_player->v.velocity);
	if (speed > 100.f)
		return;

	if ((int)sv_player->v.movetype == MOVETYPE_NONE)
		return;

	elapsed = qcvm->time - sv.autosave.time - sv.autosave.cheat;
	if (elapsed < 3.f)
		return;

	score = elapsed / interval;
	score *= q_min (100.f, (sv_player->v.health + sv_player->v.armortype * sv_player->v.armorvalue)) / 100.f;
	score += q_max (0.f, health_change) / 100.f;
	score -= (speed / 100.f) * 0.25f;
	score += sv.autosave.secret_boost * 0.25f;
	score += CLAMP (0.f, 1.f - (qcvm->time - sv_player->v.teleport_time) / 1.5f, 1.f) * 0.5f;

	if (score < 1.f)
		return;

	sv.autosave.time = qcvm->time;
	sv.autosave.cheat = 0;
	Cbuf_AddText (va ("save \"autosave/%s\" 0\n", sv.name));
}

/*
==================
Host_ServerFrame
==================
*/
void Host_ServerFrame (void)
{
	int		i, active; //johnfitz
	edict_t	*ent; //johnfitz

// run the world state
	pr_global_struct->frametime = host_frametime;

	if (sv.active) // woods #svtimer
		SV_ProcessTimerExecution();

//respond to cvar changes
	PMSV_UpdateMovevars ();

// check for new clients
	SV_CheckForNewClients ();

// read client messages
	SV_RunClients ();
	Host_Modvote_UpdateJoinMotd();

// move things around and think
// always pause in single player if in console or menus
	if (!sv.paused && (svs.maxclients > 1 || (key_dest == key_game && !cl.qcvm.implicitpause)))
		SV_Physics (host_frametime);

	SV_AntilagTrackPlayerLifetimes();

//johnfitz -- devstats
	if (cls.signon == SIGNONS)
	{
		for (i=0, active=0; i<qcvm->num_edicts; i++)
		{
			ent = EDICT_NUM(i);
			if (!ent->free)
				active++;
		}
		if (active > 600 && dev_peakstats.edicts <= 600)
			Con_DWarning ("%i edicts exceeds standard limit of 600 (max = %d).\n", active, qcvm->max_edicts);
		dev_stats.edicts = active;
		dev_peakstats.edicts = q_max(active, dev_peakstats.edicts);
	}
//johnfitz

// send all messages to the clients
	SV_SendClientMessages ();
	SV_ClearDatagram ();

	Host_CheckAutosave ();
}

/*
==================
Host_DedicatedNetworkPump

Service reliable fragment ACKs, new connection handshakes, and signon commands
between dedicated server ticks without running physics or sending extra
gameplay datagrams to already-spawned clients.
==================
*/
void Host_DedicatedNetworkPump (void)
{
	if (!sv.active)
		return;
	if (Host_Setjmp (host_abortserver))
	{
		PR_SwitchQCVM (NULL);
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	SV_RunSignonClientMessages ();
	if (sv.active)
		SV_SendSignonMessages ();
	PR_SwitchQCVM (NULL);
}

typedef struct summary_s {
	struct {
		int		skill;
		int		monsters;
		int		total_monsters;
		int		secrets;
		int		total_secrets;
	}			stats;
	char		map[countof(cl.mapname)];
	char		server[MAX_SERVER_ADDRESS_LEN];
	int			players;	// woods connected player count for (x/y) window title
} summary_t;

/*
==================
GetGameSummary - github.com/andrei-drexler/ironwail (Show game summary in window title)
==================
*/
static void GetGameSummary(summary_t* s)
{
	s->players = 0; // woods
	if (cls.state != ca_connected || cls.signon != SIGNONS)
	{
		s->map[0] = 0;
		s->server[0] = 0;
		memset(&s->stats, 0, sizeof(s->stats));
	}
	else
	{
		q_strlcpy(s->map, cl.mapname, countof(s->map));
		s->stats.skill = (int)skill.value;
		s->stats.monsters = cl.stats[STAT_MONSTERS];
		s->stats.total_monsters = cl.stats[STAT_TOTALMONSTERS];
		s->stats.secrets = cl.stats[STAT_SECRETS];
		s->stats.total_secrets = cl.stats[STAT_TOTALSECRETS];
		if (cl.gametype == GAME_DEATHMATCH && !cls.demoplayback)
		{
			int i;
			NET_HostnameCache_FormatDisplay(lastmphost, net_hostport,
				s->server, sizeof(s->server));
			for (i = 0; i < cl.maxclients; i++) // woods count connected players
				if (cl.scores && cl.scores[i].name[0])
					s->players++;
		}
		else
			s->server[0] = 0;
	}
}

static qboolean Summary_IsKnownCTFMap (const char *mapname)
{
	if (!mapname)
		return false;

	if (!q_strncasecmp (mapname, "ctf", 3) &&
		mapname[3] >= '1' && mapname[3] <= '8' &&
		mapname[4] == '\0')
		return true;

	return !q_strncasecmp (mapname, "ctf2m", 5) &&
		mapname[5] >= '1' && mapname[5] <= '8' &&
		mapname[6] == '\0';
}

qboolean Host_MapHasLevelStats (const char *mapname, int total_monsters, int total_secrets)
{
	// Known CTF maps are multiplayer maps, so don't show single-player stats
	// even when the BSP contains monsters or secrets.
	if (Summary_IsKnownCTFMap (mapname))
		return false;

	return total_monsters > 0 || total_secrets > 0;
}

static qboolean Summary_HasLevelStats (const summary_t *s)
{
	return Host_MapHasLevelStats (s->map, s->stats.total_monsters, s->stats.total_secrets);
}

/*
==================
UpdateWindowTitle - github.com/andrei-drexler/ironwail (Show game summary in window title)
==================
*/
static void UpdateWindowTitle(void)
{
	static float timeleft = 0.f;
	static summary_t last;
	summary_t current;

	timeleft -= host_frametime;
	if (timeleft > 0.f)
		return;
	timeleft = 0.125f;

	GetGameSummary(&current);
	if (!cls.demoplayback || (cl.gametype != GAME_DEATHMATCH && cls.state != ca_connected)) // woods 
		if (!strcmp(current.map, last.map) && !strcmp(current.server, last.server) &&
			current.players == last.players && // woods refresh on player join/leave
			!memcmp(&current.stats, &last.stats, sizeof(current.stats)))
			return;
	last = current;

	if (current.map[0])
	{
		char title[1024];
		unsigned char* ch;
		char ln[128];

		strcpy(ln, cl.levelname); // woods dequake
		for (ch = (unsigned char*)ln; *ch; ch++)
		{
			*ch = dequake[*ch];
			if (*ch == 10 || *ch == 13)
				*ch = ' ';
		}

		if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected) && !cls.demoplayback) // woods added connected server
{
    if (ln[0] != '\0' && Q_strcmp(ln, current.map) != 0)
        q_snprintf(title, sizeof(title), "%s (%d/%d)  |  %s (%s)  -  " ENGINE_NAME_AND_VER, current.server, current.players, cl.maxclients, ln, current.map);
    else
        q_snprintf(title, sizeof(title), "%s (%d/%d)  |  %s  -  " ENGINE_NAME_AND_VER, current.server, current.players, cl.maxclients, current.map);
}
else if (cls.demoplayback) // woods added demofile
{
    if (ln[0] != '\0' && Q_strcmp(ln, current.map) != 0)
        q_snprintf(title, sizeof(title), "%s (%s)  |  %s  -  " ENGINE_NAME_AND_VER, ln, current.map, demoplaying);
    else
        q_snprintf(title, sizeof(title), "%s  |  %s  -  " ENGINE_NAME_AND_VER, current.map, demoplaying);
}
else
{
    if (Summary_HasLevelStats(&current))
    {
        if (ln[0] != '\0')
            q_snprintf(title, sizeof(title),
                "%s (%s)  |  skill %d  |  %d/%d kills  |  %d/%d secrets  -  " ENGINE_NAME_AND_VER,
                ln, current.map,
                current.stats.skill,
                current.stats.monsters, current.stats.total_monsters,
                current.stats.secrets, current.stats.total_secrets
            );
        else
            q_snprintf(title, sizeof(title),
                "%s  |  skill %d  |  %d/%d kills  |  %d/%d secrets  -  " ENGINE_NAME_AND_VER,
                current.map,
                current.stats.skill,
                current.stats.monsters, current.stats.total_monsters,
                current.stats.secrets, current.stats.total_secrets
            );
    }
    else if (ln[0] != '\0' && Q_strcmp(ln, current.map) != 0)
        q_snprintf(title, sizeof(title),
            "%s (%s)  -  " ENGINE_NAME_AND_VER,
            ln, current.map
        );
    else
        q_snprintf(title, sizeof(title),
            "%s  -  " ENGINE_NAME_AND_VER,
            current.map
        );
}
VID_SetWindowTitle(title);
	}
	else
	{
		VID_SetWindowTitle(ENGINE_NAME_AND_VER);
	}
}

/*
==================
Host_UpdateDockBadge - woods

Reflect download and port-ping-probe activity in the platform shell UI: a
Chrome-style ring on the macOS Dock icon, or the native Windows taskbar
progress strip. Downloads take priority if both are active. Clears once the
activity finishes. Activity is ignored until it has been running for
HOST_DOCKBADGE_DELAY seconds, so quick downloads and probes never flash the
badge up at all. No-op on platforms without support.
==================
*/
#define HOST_DOCKBADGE_DELAY	2.0	// seconds of activity before the badge appears
#define HOST_DOCKBADGE_GAP		0.5	// idle gap tolerated before a run counts as finished

static void Host_UpdateDockBadge(void)
{
	extern qboolean curl_download_active;	// cl_main.c #webdl
	static int last = -1;	// last percent sent (-1 = hidden / not downloading)
	static qboolean last_port_probe = false;
	static double run_start = 0.0;	// when the current run of activity began
	static double run_seen = 0.0;	// last time that run was seen active
	double now = Sys_DoubleTime ();
	qboolean port_probe = false;
	int pct;

	if (cls.download.active || curl_download_active)
	{
		float p = cls.download.percent;
		pct = (p >= 0.f && p <= 100.f) ? (int)(p + 0.5f) : 0;	// 0 = active, size unknown
	}
	else if (NET_PortPingProbe_GetStatus() == PORTPINGPROBE_PROBING)
	{
		pct = NET_PortPingProbe_GetProgress();	// 0 = active, no probe completed yet
		port_probe = true;
	}
	else
		pct = -1;	// no shell-visible background activity

	if (pct > 100)
		pct = 100;

	if (pct >= 0)
	{
		/* the run spans whatever is busy, download or probe, so handing off
		   between them only swaps the glyph instead of hiding the badge.
		   consecutive files clear the active flag between them, so a short idle
		   gap counts as the same run rather than restarting the delay. */
		if (now - run_seen > HOST_DOCKBADGE_GAP)
			run_start = now;
		run_seen = now;

		if (now - run_start < HOST_DOCKBADGE_DELAY)
		{	// too brief to be worth showing yet - stay hidden
			pct = -1;
			port_probe = false;
		}
	}

	if (pct != last || port_probe != last_port_probe)	// only touch the dock tile when the display changes
	{
		last = pct;
		last_port_probe = port_probe;
		Sys_SetDockProgress(pct < 0 ? -1.f : pct / 100.f, port_probe);
	}
}

#define HOST_PLAYERALERT_GAP	60.0	// seconds between alerts, for players who keep reconnecting
#define HOST_MESSAGEALERT_GAP	3.0		// seconds between alerts in a burst of messages
#define HOST_MESSAGEALERT_TEXT	200		// longest message shown, within what Windows takes

#define HOST_READYALERT_POLL	0.25	// seconds between looks at who is ready
#define HOST_READYALERT_SETTLE	1.0		// seconds it has to stay true, as names and teams arrive separately
#define HOST_READYALERT_GAP		15.0	// seconds between alerts, for players who keep changing their mind

#define HOST_JOINALERT_IDLE		120.0	// seconds without input before someone looking at the game counts as away

static qboolean dockplayers_alone;		// nobody else was on the server at the last settled count
static qboolean dockplayers_alerted;	// the system notification on screen is about a join
static qboolean readyalert_shown;		// or about everyone else being ready

/* The latest join worth an alert, wherever it is shown, until the player is back. */
static struct
{
	int players;						// how many joined, 0 without one
	int slot;							// which one, if just one
	char name[MAX_SCOREBOARDNAME];
	unsigned int id;
	qboolean unsent;					// Discord didn't take it, so show it here
	char title[MAX_SCOREBOARDNAME + 32];
	char body[MAX_QPATH + 32];
} joinalert;

/* Plain ASCII: the server picks these, and the notification services want valid UTF-8. */
static void Host_AlertText(char *out, size_t size, const char *in)
{
	size_t len = 0;

	for (; *in && len + 1 < size; in++)
	{
		unsigned char c = dequake[(unsigned char)*in];
		if (c > 32 ? c < 127 : (c == 32 && len))
			out[len++] = c;
	}
	while (len && out[len - 1] == ' ')
		len--;
	out[len] = 0;
}

static int messagealerts;				// messages to show since the game last had focus
static qboolean messagealert_unsent;	// the latest of them is not shown yet
static double messagealert_next;		// when it may be
static unsigned int messagealert_read;	// changes whenever the player is here to read them
static char messagealert_title[MAX_SCOREBOARDNAME + 32];
static char messagealert_body[MAX_SCOREBOARDNAME + HOST_MESSAGEALERT_TEXT + 8];

/*
==================
Host_NotifyMessage - woods #playerbadge

A mention or direct message arrived in the background. There is one system
notification: messages take it over from a joining player, and a later message
updates it. It stays until the player returns, even if the sender leaves. what
is what the sender did, and readmark is Host_MessageReadMark from when the
message arrived: if the player has returned since, they have read it.
==================
*/
void Host_NotifyMessage(const char *sender, const char *what, const char *message, unsigned int readmark)
{
	char name[MAX_SCOREBOARDNAME], text[HOST_MESSAGEALERT_TEXT];

	if (isDedicated || VID_HasInputFocus () || readmark != messagealert_read)
		return;

	Host_AlertText (name, sizeof(name), sender);
	if (!name[0])
		q_strlcpy (name, "A player", sizeof(name));
	Host_AlertText (text, sizeof(text), message);
	if (strlen (text) == sizeof(text) - 1)
		strcpy (text + sizeof(text) - 4, "...");

	if (++messagealerts == 1)
	{
		q_snprintf (messagealert_title, sizeof(messagealert_title), "%s %s", name, what);
		q_strlcpy (messagealert_body, text[0] ? text : "(empty message)", sizeof(messagealert_body));
	}
	else
	{
		q_snprintf (messagealert_title, sizeof(messagealert_title), "%d new messages", messagealerts);
		q_snprintf (messagealert_body, sizeof(messagealert_body), "%s: %s", name, text);
	}
	messagealert_unsent = true;	// Host_UpdateMessageAlert shows it
}

unsigned int Host_MessageReadMark(void)
{
	return messagealert_read;
}

static void Host_UpdateMessageAlert(void)
{
	double now = Sys_DoubleTime ();

	if (!messagealert_unsent || now < messagealert_next)
		return;
	messagealert_next = now + HOST_MESSAGEALERT_GAP;
	messagealert_unsent = false;
	dockplayers_alerted = readyalert_shown = false;	// this replaces it
	Sys_ShowPlayerAlert (messagealert_title, messagealert_body);
}

static void Host_ClearMessageAlert(void)
{
	messagealert_read++;
	messagealert_next = 0;
	if (!messagealerts)
		return;
	messagealerts = 0;
	messagealert_unsent = false;
	Sys_ClearPlayerAlert ();
}

/* Whether those who joined are no longer all here, or not by that name. */
static qboolean Host_JoinAlertIsStale(int others)
{
	const scoreboard_t *score;

	if (others < joinalert.players)
		return true;
	if (joinalert.players != 1)
		return false;
	if (joinalert.slot >= cl.maxclients)
		return true;
	score = &cl.scores[joinalert.slot];
	return !CL_ScoreIsPlaying (score) || strcmp (score->name, joinalert.name);
}

/*
==================
Host_JoinAlertIsCurrent - woods #playerbadge

Whether a join is still news: the player has not been back, and whoever joined
is still here. The scoreboard says nothing during a map change.
==================
*/
qboolean Host_JoinAlertIsCurrent(unsigned int id)
{
	int others;

	if (!joinalert.players || joinalert.id != id || cls.state != ca_connected)
		return false;
	if (cls.signon != SIGNONS)
		return true;
	CL_CountPlayers (&others);
	return !Host_JoinAlertIsStale (others);
}

/* Discord didn't take a join. Host_UpdateJoinAlert shows it here if that still helps. */
void Host_NotifyJoin(unsigned int id)
{
	if (Host_JoinAlertIsCurrent (id))
		joinalert.unsent = true;
}

static void Host_UpdateJoinAlert(void)
{
	if (!joinalert.unsent)
		return;
	joinalert.unsent = false;
	if (VID_HasInputFocus () || messagealerts || readyalert_shown || !Host_JoinAlertIsCurrent (joinalert.id))
		return;
	dockplayers_alerted = true;
	Sys_ShowPlayerAlert (joinalert.title, joinalert.body);
}

/*
==================
Host_PlayerJoined - woods #playerbadge

Someone joined while we were waiting alone on a server and not there to see it.
Discord gets it if asked to, or else there is a system notification, unless that
is showing messages.
==================
*/
static void Host_PlayerJoined(int players, int others)
{
	static double next_alert;
	const qboolean discord = Discord_WantsJoins ();
	double now = Sys_DoubleTime ();
	char name[MAX_SCOREBOARDNAME], map[MAX_QPATH], count[32];
	int i;

	if (now < next_alert || (messagealerts && !discord))
		return;
	next_alert = now + HOST_PLAYERALERT_GAP;

	joinalert.id++;
	joinalert.players = others;
	if (others > 1)
		q_snprintf (joinalert.title, sizeof(joinalert.title), "%d players joined", others);
	else
	{
		for (i = 0; i < cl.maxclients - 1; i++)
			if (i != cl.playerentity - 1 && CL_ScoreIsPlaying (&cl.scores[i]))
				break;
		joinalert.slot = i;
		q_strlcpy (joinalert.name, cl.scores[i].name, sizeof(joinalert.name));
		Host_AlertText (name, sizeof(name), cl.scores[i].name);
		q_snprintf (joinalert.title, sizeof(joinalert.title), "%s joined", name[0] ? name : "A player");
	}
	Host_AlertText (map, sizeof(map), cl.mapname);
	q_snprintf (count, sizeof(count), "%d of %d players", players, cl.maxclients);
	q_snprintf (joinalert.body, sizeof(joinalert.body), "%s \xc2\xb7 %s", map, count);

	joinalert.unsent = !discord || !Discord_NotifyJoin (joinalert.title, count, joinalert.id);
}

static void Host_ClearPlayerAlert(void)
{
	if (!dockplayers_alerted)
		return;
	dockplayers_alerted = false;
	Sys_ClearPlayerAlert ();
}

static void Host_ClearJoinAlert(void)
{
	joinalert.players = 0;
	joinalert.unsent = false;
	Host_ClearPlayerAlert ();
}

/*
==================
Host_UpdateReadyAlert - woods #smartstatus

Everyone else became ready while the player was in another app, so the match
waits for them alone. If that was already so when they left, they know. It
replaces whatever other notification is showing, and goes away if it stops
being true.
==================
*/
static void Host_UpdateReadyAlert(qboolean focus)
{
	static qboolean was_here = true;
	static qboolean known;		// they have seen it or been told
	static double since, next_poll, next_alert;
	double now = Sys_DoubleTime ();
	qboolean last;

	if (!focus && !was_here && now < next_poll)
		return;
	next_poll = now + HOST_READYALERT_POLL;

	last = !focus && cls.state == ca_connected && !cls.demoplayback &&
		cls.signon == SIGNONS && Sbar_IsLastUnready ();
	if (was_here)
		known = last;
	was_here = focus;
	if (!last)
	{
		known = false;
		since = 0;
		if (readyalert_shown)
		{
			readyalert_shown = false;
			Sys_ClearPlayerAlert ();
		}
		return;
	}
	if (known)
		return;
	if (!since)
		since = now;
	if (now - since < HOST_READYALERT_SETTLE || now < next_alert)
		return;
	known = true;
	next_alert = now + HOST_READYALERT_GAP;
	dockplayers_alerted = false;	// this replaces it
	readyalert_shown = true;
	Sys_ShowPlayerAlert ("Everyone else is ready", "The match is waiting for you");
}

/*
==================
Host_UpdateDockPlayers - woods #playerbadge

While the game is in the background, show how many players are on the server on
the Dock or taskbar icon, as long as at least one of them is someone else. A
new count has to hold for HOST_DOCKPLAYERS_SETTLE seconds, and the old one is
kept through map changes, so reconnects and name bursts don't flicker.
==================
*/
#define HOST_DOCKPLAYERS_POLL	0.25	// seconds between scoreboard scans
#define HOST_DOCKPLAYERS_SETTLE	1.5		// seconds a new count must hold

static int dockplayers_settled, dockplayers_settled_max;	// count to show in the background
static int dockplayers_pending, dockplayers_pending_max;	// latest count, not yet settled
static int dockplayers_shown, dockplayers_shown_max;		// last values sent to the shell

void Host_UpdateDockPlayers(void)
{
	static double pending_since, next_poll;
	static double focus_since;	// in realtime, as input is
	static qboolean had_focus;
	static qboolean watched;	// at any time since the last scan
	static qboolean seen;		// the player was there since someone joined
	const qboolean focus = VID_HasInputFocus ();
	qboolean here = focus;
	double now = Sys_DoubleTime ();
	int players, others;

	/* Only Discord can reach someone who walked away with the game in front.
	   Switching back to it isn't input, but does mean they are there. */
	if (focus && !had_focus)
		focus_since = realtime;
	had_focus = focus;
	if (focus && Discord_WantsJoins () &&
		realtime - q_max (focus_since, CL_LastUserInputTime ()) >= HOST_JOINALERT_IDLE)
		here = false;

	if (cls.state != ca_connected || cls.demoplayback || cls.signon != SIGNONS)
		watched = here;
	else if (here)
		watched = true;

	if (cls.state == ca_connected && !cls.demoplayback && cls.signon == SIGNONS && now >= next_poll)
	{
		next_poll = now + HOST_DOCKPLAYERS_POLL;
		players = CL_CountPlayers (&others);
		if (!others)
			players = 0;
		seen = others && (seen || watched);
		watched = here;

		if (players != dockplayers_pending || cl.maxclients != dockplayers_pending_max)
		{
			dockplayers_pending = players;
			dockplayers_pending_max = cl.maxclients;
			pending_since = now;
		}
		else if (now - pending_since >= HOST_DOCKPLAYERS_SETTLE)
		{
			dockplayers_settled = dockplayers_pending;
			dockplayers_settled_max = dockplayers_pending_max;
			if (joinalert.players && Host_JoinAlertIsStale (others))
				Host_ClearJoinAlert ();
			if (dockplayers_alone && others && !seen)
				Host_PlayerJoined (players, others);
			dockplayers_alone = !others && cl.maxclients > 1;
		}
	}

	if (cls.state == ca_connected && !cls.demoplayback && cls.signon == SIGNONS && cl.maxclients > 1 && !focus)
		Sys_PreparePlayerAlert ();
	if (here)
		Host_ClearJoinAlert ();
	if (focus)
	{
		Host_ClearPlayerAlert ();
		Host_ClearMessageAlert ();
	}
	Host_UpdateReadyAlert (focus);
	Host_UpdateMessageAlert ();
	Host_UpdateJoinAlert ();

	players = focus ? 0 : dockplayers_settled;
	if (players != dockplayers_shown || (players && dockplayers_settled_max != dockplayers_shown_max))
	{
		dockplayers_shown = players;
		dockplayers_shown_max = dockplayers_settled_max;
		Sys_SetDockPlayers (players, dockplayers_settled_max);
	}
}

/*
==================
Host_ClearDockPlayers - woods #playerbadge

Forget the count when a connection ends. Going straight to another server or a
local game never leaves a frame in the disconnected state, so this can't be
noticed by polling.
==================
*/
void Host_ClearDockPlayers(void)
{
	dockplayers_settled = dockplayers_settled_max = 0;
	dockplayers_pending = dockplayers_pending_max = 0;
	dockplayers_alone = false;
	Host_ClearJoinAlert ();
	if (dockplayers_shown)
	{
		dockplayers_shown = 0;
		Sys_SetDockPlayers (0, 0);
	}
}

static qboolean CL_QueueClientStringCommand(const char *command)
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

csqc_status_t cl_csqcstatus;

/* Check whether needle appears as any NUL-terminated string or string suffix
 * in the progs string lump (QCC compilers may tail-merge identical suffixes).
 * Returns true conservatively if the lump is not NUL-terminated. */
static qboolean PR_StringTableMayContain (const char *strings, int len, const char *needle)
{
	size_t nlen = strlen (needle);
	int i = 0;

	while (i < len)
	{
		const char *nul = (const char *)memchr (strings + i, '\0', (size_t)(len - i));
		size_t slen;
		if (!nul)
			return true;	// unterminated lump: let PR_LoadProgs validate it
		slen = (size_t)(nul - (strings + i));
		if (slen >= nlen && !memcmp (strings + i + (slen - nlen), needle, nlen))
			return true;
		i += (int)slen + 1;
	}
	return false;
}

/* Fast pre-check for merged SSQC+CSQC progs.dat so normal maps/demos don't
 * parse, CRC, hash, and patch a 400KB+ progs.dat just to discard it. */
static qboolean CL_ProgsMayHaveMergedCSQC (const char *filename)
{
	fshandle_t f;
	dprograms_t hdr;
	int filesize, i;
	char *strings;
	qboolean found = false;

	if (sv.active && sv.qcvm.progs)
	{
		qcvm_t *saved = qcvm;
		PR_SwitchQCVM (NULL);
		PR_SwitchQCVM (&sv.qcvm);
		found = ED_FindFunction ("CSQC_DrawHud") != NULL ||
			ED_FindFunction ("CSQC_UpdateView") != NULL;
		PR_SwitchQCVM (NULL);
		PR_SwitchQCVM (saved);
		return found;
	}

	filesize = COM_FOpenFile (filename, &f, NULL);
	if (!FS_IsOpen (&f))
		return false;
	if (filesize < (int)sizeof(hdr))
	{
		FS_fclose (&f);
		return true;	// let PR_LoadProgs emit its normal diagnostic
	}
	if (FS_fread (&hdr, sizeof(hdr), 1, &f) != 1)
	{
		FS_fclose (&f);
		return true;
	}
	for (i = 0; i < (int)(sizeof(hdr) / 4); i++)
		((int *)&hdr)[i] = LittleLong (((int *)&hdr)[i]);
	if (hdr.version != PROG_VERSION || hdr.crc != PROGHEADER_CRC)
	{
		FS_fclose (&f);
		return true;	// let PR_LoadProgs emit its normal diagnostic
	}
	if (hdr.ofs_strings < 0 || hdr.numstrings <= 0 ||
		hdr.ofs_strings >= filesize || hdr.numstrings > filesize - hdr.ofs_strings)
	{
		FS_fclose (&f);
		return true;
	}
	if (FS_fseek (&f, hdr.ofs_strings, SEEK_SET) != 0)
	{
		FS_fclose (&f);
		return true;
	}
	strings = (char *) malloc ((size_t)hdr.numstrings);
	if (!strings)
	{
		FS_fclose (&f);
		return true;
	}
	if (FS_fread (strings, 1, (size_t)hdr.numstrings, &f) == (size_t)hdr.numstrings)
	{
		found = PR_StringTableMayContain (strings, hdr.numstrings, "CSQC_DrawHud") ||
			PR_StringTableMayContain (strings, hdr.numstrings, "CSQC_UpdateView");
	}
	else
		found = true;
	free (strings);
	FS_fclose (&f);
	return found;
}

static qboolean CL_LoadCSProgs(void)
{
	qboolean fullcsqc = false;
	int i;
	PR_ClearProgs(&cl.qcvm);
	PR_SwitchQCVM(&cl.qcvm);
	cl_csqcstatus.loaded = false;
	cl_csqcstatus.announce = false;
	cl_csqcstatus.file[0] = '\0';
	cl_csqcstatus.size = cl_csqcstatus.hash = 0;
	if (!pr_checkextension.value)
		q_strlcpy(cl_csqcstatus.state, "disabled (pr_checkextension 0)", sizeof(cl_csqcstatus.state));
	else if (cl_nocsqc.value)
		q_strlcpy(cl_csqcstatus.state, "disabled (cl_nocsqc 1)", sizeof(cl_csqcstatus.state));
	if (pr_checkextension.value && !cl_nocsqc.value)
	{	//only try to use csqc if qc extensions are enabled.
		char versionedname[MAX_QPATH];
		char specifiedname[MAX_QPATH];
		char sizebuf[32];
		unsigned int csqchash;
		size_t csqcsize;
		const char *val;
		val = Info_GetKey(cl.serverinfo, "*csprogs", versionedname, sizeof(versionedname));
		csqchash = (unsigned int)strtoul(val, NULL, 0);
		if (*val)
			snprintf(versionedname, MAX_QPATH, "csprogsvers/%x.dat", csqchash);
		else
			*versionedname = 0;
		csqcsize = strtoul(Info_GetKey(cl.serverinfo, "*csprogssize", sizebuf, sizeof(sizebuf)), NULL, 0);

		val = Info_GetKey(cl.serverinfo, "*csprogsname", specifiedname, sizeof(specifiedname));

		//try csprogs.dat first, then fall back on progs.dat in case someone tried merging the two.
		// Require a client drawing entry point before accepting a module.
		const char *candidates[4];
		const char *loadedname = NULL, *rejectedname = NULL;
		int c;
		// local game: the server hashed our own csprogs.dat, so never let a
		// csprogsvers/ file (which any remote server can plant) or a renamed
		// module stand in for it and win full csqc on a 32-bit checksum match.
		candidates[0] = sv.active ? "" : versionedname;
		candidates[1] = sv.active ? "" : val;
		candidates[2] = "csprogs.dat";
		candidates[3] = "progs.dat";	// merged progs: no DrawScores-only modules here
		for (c = 0; c < 4 && !loadedname; c++)
		{
			if (!*candidates[c])
				continue;
			if (c == 3 && !CL_ProgsMayHaveMergedCSQC (candidates[c]))
				continue;
			if (PR_LoadProgs(candidates[c], false, PROGHEADER_CRC, pr_csqcbuiltins, pr_csqcnumbuiltins))
			{
				if (qcvm->extfuncs.CSQC_DrawHud || qcvm->extfuncs.CSQC_UpdateView ||
					(c < 3 && qcvm->extfuncs.CSQC_DrawScores))
					loadedname = candidates[c];
			}
			else if (c < 3 && !rejectedname && COM_FileExists(candidates[c], NULL))
				rejectedname = candidates[c];	// PR_LoadProgs printed why (crc/abi)
		}
		if (*versionedname && !loadedname)
		{	// the server has csqc and nothing usable loaded: say so on connect
			if (rejectedname)
				q_snprintf(cl_csqcstatus.state, sizeof(cl_csqcstatus.state), "not loaded (%s: unsupported format)", rejectedname);
			else
				q_strlcpy(cl_csqcstatus.state, "not loaded (no module available)", sizeof(cl_csqcstatus.state));
			cl_csqcstatus.announce = true;
		}
		else if (!loadedname)
			q_strlcpy(cl_csqcstatus.state, "not loaded (server has none)", sizeof(cl_csqcstatus.state));
		if (loadedname)
		{
			q_strlcpy(cl_csqcstatus.file, loadedname, sizeof(cl_csqcstatus.file));
			cl_csqcstatus.size = (unsigned int)qcvm->progssize;
			cl_csqcstatus.hash = qcvm->progshash;
			qcvm->max_edicts = CLAMP (MIN_EDICTS,(int)max_edicts.value,MAX_EDICTS);
			qcvm->edicts = (edict_t *) malloc (qcvm->max_edicts*qcvm->edict_size);
			qcvm->num_edicts = qcvm->reserved_edicts = 1;
			memset(qcvm->edicts, 0, qcvm->num_edicts*qcvm->edict_size);
			for (i = 0; i < qcvm->num_edicts; i++)
				EDICT_NUM(i)->baseline = nullentitystate;

			//in terms of exploit protection this is kinda pointless as someone can just strip out this check and compile themselves. oh well.
			if ((*versionedname && qcvm->progshash == csqchash && (!csqcsize || qcvm->progssize == csqcsize)) || cls.demoplayback)
				fullcsqc = true;
			else
			{	//okay, it doesn't match. full csqc is disallowed to prevent cheats, but we still allow simplecsqc...
				if (!qcvm->extfuncs.CSQC_DrawHud && !qcvm->extfuncs.CSQC_DrawScores)
				{	//no simplecsqc entry points... abort entirely!
					q_snprintf(cl_csqcstatus.state, sizeof(cl_csqcstatus.state),
						"not loaded (%s doesn't match the server and has no simple CSQC callbacks)", loadedname);
					cl_csqcstatus.file[0] = '\0';
					cl_csqcstatus.announce = !!*versionedname;
					PR_ClearProgs(qcvm);
					PR_SwitchQCVM(NULL);
					return true;
				}
				fullcsqc = false;
				qcvm->nogameaccess = true;

				qcvm->extfuncs.CSQC_Input_Frame = 0;		//prevent reading/writing input frames (no wallhacks please).
				qcvm->extfuncs.CSQC_UpdateView = 0;		//will probably bug out. block it.
				qcvm->extfuncs.CSQC_Ent_Spawn = 0;
				qcvm->extfuncs.CSQC_Ent_Update = 0;		//don't let the qc know where ents are... the server should prevent this, but make sure the user didn't cheese a 'cmd enablecsqc'
				qcvm->extfuncs.CSQC_Ent_Remove = 0;
				qcvm->extfuncs.CSQC_Parse_StuffCmd = 0;	//don't allow blocking stuffcmds... though we can't prevent cvar queries+sets, so this is probably futile...

				qcvm->extglobals.clientcommandframe = NULL;	//input frames are blocked, so don't bother to connect these either.
				qcvm->extglobals.servercommandframe = NULL;
			}

			qcvm->rotatingbmodelmode = ROTATINGBMODEL_EXTERNAL_ANGLES;	//CSQC consumes server-provided angles.
			qcvm->GetModel = PR_CSQC_GetModel;
			//set a few globals, if they exist
			if (qcvm->extglobals.maxclients)
				*qcvm->extglobals.maxclients = cl.maxclients;
			pr_global_struct->time = qcvm->time = cl.time;
			pr_global_struct->mapname = PR_SetEngineString(cl.mapname);
			pr_global_struct->total_monsters = cl.statsf[STAT_TOTALMONSTERS];
			pr_global_struct->total_secrets = cl.statsf[STAT_TOTALSECRETS];
			pr_global_struct->deathmatch = cl.gametype;
			pr_global_struct->coop = (cl.gametype == GAME_COOP) && cl.maxclients != 1;
			if (qcvm->extglobals.player_localnum)
				*qcvm->extglobals.player_localnum = cl.viewentity-1;	//this is a guess, but is important for scoreboards.

			//set a few worldspawn fields too
			qcvm->edicts->v.solid = SOLID_BSP;
			qcvm->edicts->v.movetype = MOVETYPE_PUSH;
			qcvm->edicts->v.modelindex = 1;
			qcvm->edicts->v.model = PR_SetEngineString(cl.worldmodel->name);
			VectorCopy(cl.worldmodel->mins, qcvm->edicts->v.mins);
			VectorCopy(cl.worldmodel->maxs, qcvm->edicts->v.maxs);
			qcvm->edicts->v.message = PR_SetEngineString(cl.levelname);
			PR_InvalidateFindEntvar (qcvm, model);
			PR_InvalidateFindEntvar (qcvm, message);

			//and call the init function... if it exists.
			qcvm->worldmodel = cl.worldmodel;
			SV_ClearWorld();
			PR_CSQC_SyncGlobals();
			if (qcvm->extfuncs.CSQC_Init)
			{
				int maj = (int)QUAKESPASM_VERSION;
				int min = (QUAKESPASM_VERSION-maj) * 100;
				G_FLOAT(OFS_PARM0) = fullcsqc;
				G_INT(OFS_PARM1) = PR_SetEngineString("QuakeSpasm-Spiked");
				G_FLOAT(OFS_PARM2) = 10000*maj + 100*(min) + QUAKESPASM_VER_PATCH;
				PR_ExecuteProgram(qcvm->extfuncs.CSQC_Init);
			}
			PR_CSQC_RendererRestarted(true);
			if (qcvm->extfuncs.CSQC_WorldLoaded)
				PR_ExecuteProgram(qcvm->extfuncs.CSQC_WorldLoaded);
			qcvm->worldlocked = true;

			if (fullcsqc)
				q_strlcpy(cl_csqcstatus.state, cls.demoplayback ? "full (demo)" : "full", sizeof(cl_csqcstatus.state));
			else
				q_strlcpy(cl_csqcstatus.state, *versionedname ? "limited (doesn't match the server's module)" :
					"limited (server has no csqc)", sizeof(cl_csqcstatus.state));
			cl_csqcstatus.loaded = true;
			cl_csqcstatus.announce = true;

			if (fullcsqc)
			{
				//let the server know.
				if (!CL_QueueClientStringCommand("enablecsqc"))
				{
					PR_SwitchQCVM(NULL);
					return false;
				}
			}
		}
		else
		{
			PR_ClearProgs(qcvm);
			qcvm->worldmodel = cl.worldmodel;
			SV_ClearWorld();
		}
	}
	else
	{	//always initialsing at least part of it, allowing us to share some state with prediction.
		qcvm->worldmodel = cl.worldmodel;
		SV_ClearWorld();
	}
	PR_SwitchQCVM(NULL);
	return true;
}

void Host_RunCvarMigrations (void) // woods #migration
{
	cvar_t	*cv;
	int	schema = (int)cl_migration_schema.value;
	int	original_schema = schema;

	if (schema < 1)
	{
		cv = Cvar_FindVar ("cl_web_download_url");
		if (cv && !q_strcasecmp (cv->string, "q1tools.github.io"))
		{
			Cvar_Set ("cl_web_download_url", "q1tools/q1tools.github.io");
			Con_Printf ("Migrated cl_web_download_url to q1tools/q1tools.github.io\n");
		}

		cv = Cvar_FindVar ("cl_afk");
		if (cv && !q_strcasecmp (cv->string, "1"))
		{
			Cvar_Set ("cl_afk", "0");
			Con_Printf ("Migrated cl_afk to 0\n");
		}

		schema = 1;
	}

	if (schema < 2)
	{
		// woods #collinear -- was r_remove_collinear_vertices 0 -> 1; the cvar is
		// gone (degenerate fans are rotated or re-triangulated at load), nothing to migrate

		schema = 2;
	}

	if (schema < 3)
	{
		// woods #routline -- pick up the clientside candle models added to
		// the r_nooutline_list/r_noshadow_list defaults without clobbering
		// user customizations.
		static const char *const candles[] = {
			"progs/candle.mdl", "progs/candle1.mdl", "progs/candle2.mdl",
			"progs/candle3.mdl", "progs/misc_candle1.mdl",
			"progs/misc_candle2.mdl", "progs/misc_candle3.mdl",
		};
		static const char *const lists[] = { "r_nooutline_list", "r_noshadow_list" };
		extern qboolean nameInList (const char *list, const char *name);
		int	l;

		for (l = 0; l < (int)Q_COUNTOF(lists); l++)
		{
			cv = Cvar_FindVar (lists[l]);
			if (cv)
			{
				char	*list;
				size_t	len, needed;
				int	i;
				qboolean added = false;

				needed = strlen (cv->string);
				for (i = 0; i < (int)Q_COUNTOF(candles); i++)
				{
					size_t candle_len, extra;

					if (nameInList (cv->string, candles[i]))
						continue;
					candle_len = strlen (candles[i]);
					extra = candle_len + (needed ? 1 : 0);
					if (extra < candle_len || needed > SIZE_MAX - extra - 1)
						Sys_Error ("Host_RunCvarMigrations: cvar value too long");
					needed += extra;
					added = true;
				}
				if (added)
				{
					list = (char *) Q_malloc (needed + 1);
					len = strlen (cv->string);
					memcpy (list, cv->string, len);
					for (i = 0; i < (int)Q_COUNTOF(candles); i++)
					{
						size_t candle_len;

						if (nameInList (cv->string, candles[i]))
							continue;
						if (len)
							list[len++] = ',';
						candle_len = strlen (candles[i]);
						memcpy (list + len, candles[i], candle_len);
						len += candle_len;
					}
					list[len] = 0;
					Cvar_Set (lists[l], list);
					Con_Printf ("Migrated %s: added candle models\n", lists[l]);
					free (list);
				}
			}
		}

		schema = 3;
	}

	if (schema < 4)
	{
		char	*legacy_chatmode = NULL;
		char	*current_chatmode = NULL;

		// woods #migration -- cl_say is no longer registered, so read its old
		// archived value directly. Prefer an explicit cl_chatmode setting when a
		// config contains both names.
		if (CFG_OpenConfig ("config.cfg") == 0)
		{
			legacy_chatmode = CFG_ReadCvarValue ("cl_say");
			current_chatmode = CFG_ReadCvarValue ("cl_chatmode");
			CFG_CloseConfig ();
		}

		if (legacy_chatmode && !current_chatmode)
		{
			Cvar_Set ("cl_chatmode", legacy_chatmode);
			Con_Printf ("Migrated cl_say to cl_chatmode\n");
		}

		// "seta cl_say" creates a temporary user cvar while the old config is
		// executing. Do not archive that placeholder back into the new config.
		cv = Cvar_FindVar ("cl_say");
		if (cv && (cv->flags & CVAR_USERDEFINED))
			cv->flags &= ~(CVAR_ARCHIVE | CVAR_SETA);

		free (legacy_chatmode);
		free (current_chatmode);
		schema = 4;
	}

	if (schema != original_schema)
	{
		Cvar_SetValue ("cl_migration_schema", (float)schema);
		Con_DPrintf ("Cvar migrations applied: %d -> %d\n", original_schema, schema);
	}
}

/*
==================
Main-thread deferred calls

Replaces SDL_AddTimer for callbacks that touch engine state (Cbuf, console,
client globals). SDL timer callbacks run on a separate thread, so doing that
work there races the main thread and can crash (e.g. Con_Printf -> SCR_UpdateScreen
-> OpenGL off-thread). These run from _Host_Frame on the main thread instead.

Host_DeferCall returns a handle (0 if the table is full). Cancellation is by
handle and is ABA-safe: a stale handle never matches a reused slot, so it just
no-ops. The callback owns its param (free it in the callback); cancellation does
not free it.
==================
*/
#define HOST_MAX_DEFERS	32
typedef struct {
	qboolean	active;
	int		id;
	double		due;
	void		(*fn)(void *);
	void		*param;
} hostdefer_t;
static hostdefer_t	host_defers[HOST_MAX_DEFERS];
static int		host_defer_nextid = 1;

int Host_DeferCall (double delay_seconds, void (*fn)(void *), void *param)
{
	int i;
	for (i = 0; i < HOST_MAX_DEFERS; i++)
		if (!host_defers[i].active)
		{
			host_defers[i].active = true;
			host_defers[i].id = host_defer_nextid++;
			if (host_defer_nextid <= 0)
				host_defer_nextid = 1;
			host_defers[i].due = realtime + delay_seconds;
			host_defers[i].fn = fn;
			host_defers[i].param = param;
			return host_defers[i].id;
		}
	return 0;	// table full -- drop rather than risk corruption
}

void Host_CancelDeferredCall (int handle)
{
	int i;
	if (handle <= 0)
		return;
	for (i = 0; i < HOST_MAX_DEFERS; i++)
		if (host_defers[i].active && host_defers[i].id == handle)
		{
			host_defers[i].active = false;
			return;
		}
}

static void Host_RunDeferredCalls (void)	// main thread, once per frame
{
	int i;
	for (i = 0; i < HOST_MAX_DEFERS; i++)
		if (host_defers[i].active && realtime >= host_defers[i].due)
		{
			void (*fn)(void *) = host_defers[i].fn;
			void *param = host_defers[i].param;
			host_defers[i].active = false;	// clear before calling (callback may re-arm)
			fn (param);
		}
}

static void Host_AccumulateInput (qboolean use_monotonic_dt)
{
	if (!use_monotonic_dt)
	{
		host_input_time = realtime;
		CL_AccumulateCmd ();
		return;
	}

	{
		double saved_frametime = host_frametime;
		double input_dt = (host_input_time > 0.0 && realtime >= host_input_time)
			? (realtime - host_input_time) : host_frametime;
		host_input_time = realtime;
		if (host_timescale.value > 0)
			input_dt *= host_timescale.value;
		else if (host_framerate.value > 0)
			input_dt = host_framerate.value;
		else
			input_dt = CLAMP (0.0, input_dt, 0.1);
		host_frametime = input_dt;
		CL_AccumulateCmd ();
		host_frametime = saved_frametime;
	}
}

static void Host_ApplySendPhaseCorrection (double render_frametime)
{
	if (host_netinterval > 0.f && host_timescale.value <= 0 && host_framerate.value <= 0 &&
		render_frametime <= host_netinterval * 1.05)
	{
		double corr = CL_ComputeSendPhaseCorrection (Sys_DoubleTime (), host_netinterval);
		if (corr != 0.0)
			host_net_accumtime = CLAMP (-0.002, host_net_accumtime + corr, host_netinterval * 0.85);
	}
}

static void Host_TryRemoteEventPump (int wake)
{
	qboolean remote_wakeup = Host_RemoteNetWakeupActive ();
	qboolean remote_signon = Host_RemoteSignonFastWait ();

	if (!remote_wakeup && !remote_signon)
		return;

	if (remote_wakeup && ((wake & SYS_WAIT_INPUT) || Sys_HasPendingActionInput ()))
	{
		Key_UpdateForDest ();
		IN_UpdateInputMode ();
		Sys_SendKeyEvents ();
		Cbuf_Execute ();
		if (cls.state == ca_connected && !cls.demoplayback && !sv.active)
			CL_FlushReliable ();
	}

	if (((wake & SYS_WAIT_EVENT) || NET_QSocketHasPendingRead (cls.netcon)) &&
		cls.state == ca_connected && !cls.demoplayback && !sv.active)
	{
		CL_ReadFromServerPackets (false, false);
		if (remote_signon && cls.state == ca_connected)
			CL_FlushReliable ();
	}
}

static void Host_LateInputPoll (void)
{
	if (cl_lowlatency.value <= 0 || isDedicated || cls.state != ca_connected ||
		cls.signon != SIGNONS || cls.demoplayback || cl.paused ||
		key_dest != key_game || CL_InCutscene ())
		return;
	if (!Sys_HasPendingInput () && !IN_HasPendingEvents ())
		return;

	IN_PollPendingEvents ();
	Cbuf_Execute ();
	if (cls.state == ca_connected && cls.signon == SIGNONS && !cls.demoplayback)
	{
		IN_MouseMove (NULL);
		CL_RefreshLiveLerpAngles ();
		if (!sv.active)
			CL_FlushReliable ();
	}
}

static qboolean Host_TryRemoteNetWakeup (void)
{
	double saved_frametime;

	if (!Host_RemoteNetWakeupActive () || host_net_accumtime < host_netinterval)
		return false;

	host_early_wake_streak = 0;
	saved_frametime = host_frametime;
	host_net_accumtime -= host_netinterval;
	if (host_net_accumtime >= host_netinterval)
		host_net_accumtime = fmod (host_net_accumtime, host_netinterval);

	Key_UpdateForDest ();
	IN_UpdateInputMode ();
	Sys_SendKeyEvents ();
	Cbuf_Execute ();

	if (cls.state == ca_connected && cls.signon == SIGNONS && !cls.demoplayback && !sv.active)
	{
		CL_ReadFromServerPackets (true, false);

		if (cls.state == ca_connected)
		{
			Host_AccumulateInput (true);
			host_frametime = host_netinterval;
			if (host_timescale.value > 0)
				host_frametime *= host_timescale.value;
			else if (host_framerate.value)
				host_frametime = host_framerate.value;
			CL_SendCmd ();
			Host_ApplySendPhaseCorrection (saved_frametime);
			CL_FlushReliable ();
			Cbuf_Waited ();
		}
	}
	host_frametime = saved_frametime;
	return true;
}

/*
==================
Host_Frame

Runs all active servers
==================
*/
void _Host_Frame (double time)
{
	static double		time1 = 0;
	static double		time2 = 0;
	static double		time3 = 0;
	int			pass1, pass2, pass3;
	qboolean	signon_steps;
	qboolean	read_before_send = false;
	qboolean	remote_wakeup = false;

	if (Host_Setjmp (host_abortserver) )
	{
		FrameCapture_Unwind ();
		return;			// something bad happened, or the server disconnected
	}

// keep the random time dependent
	rand ();

// decide the simulation time
	if (host_netinterval)
		host_net_accumtime += CLAMP(0, time, 0.2);	//for renderer/server isolation
	else
		host_net_accumtime = 0.0;
	if (!Host_FilterTime (time))
	{
		int wake = host_last_wait_wake;
		host_last_wait_wake = 0;
		FrameCapture_FrameRejected ();

		// JPG - if we're not doing a frame, still check for lagged moves to send // woods #pqlag
		if (!isDedicated && CL_HasQueuedLagMoves ())
			CL_SendLagMove ();
		if (!Host_TryRemoteNetWakeup () && wake)
			Host_TryRemoteEventPump (wake);
		if (NET_PortPingProbe_IsPairing () && !isDedicated &&
			cls.state == ca_connected && !cls.demoplayback && !sv.active)
		{
			CL_ReadFromServerPackets (false, false);
			NET_PortPingProbe_PollPairing ();
		}
		return;			// don't run too fast, or packets will flood out
	}
	host_last_wait_wake = 0;
	host_early_wake_streak = 0;
	host_framestart = Sys_DoubleTime ();
	FrameCapture_FrameStart (); // woods #framecapture
	if (!isDedicated && CL_HasQueuedLagMoves ()) // woods #pqlag -- drain due moves on accepted frames too (fixes uncapped FPS overshoot)
		CL_SendLagMove ();
	if (!isDedicated) // woods  -- don't call the input functions in dedicated servers (vkquake)
	{ 
		Host_NetfpsProbe_Frame ();

		// get new key events (Sys_SendKeyEvents also runs IN_Commands)
		FRAMECAPTURE_BEGIN (FC_INPUT);
		Key_UpdateForDest ();
		IN_UpdateInputMode ();
		Sys_SendKeyEvents ();
		FRAMECAPTURE_END ();
	}

//check the stdin for commands (dedicated servers)
	Host_GetConsoleCommands ();

// process console commands
	FRAMECAPTURE_BEGIN (FC_COMMANDS);
	Cbuf_Execute ();
	FRAMECAPTURE_END ();

	if (!isDedicated)
	{
		/* Audio-browser isolation must not depend on the menu draw path running.
		 * Run after commands so scripted menu transitions release it immediately. */
		M_AudioBrowser_CloseIfInactive();
		CL_Demo_Frame();
		CL_ConnectFrame();

		Con_UpdateCenterPrint ();	// woods #centerlog -- flush deferred centerprint (main thread)
	}
	Con_FlushThreadPrints ();
	Host_RunDeferredCalls ();	// run main-thread deferred calls (replaces unsafe SDL_AddTimer work)

	FRAMECAPTURE_BEGIN (FC_NET);
	NET_Poll();
	FRAMECAPTURE_END ();
	URI_Frame(); // woods #uri
	CL_AsyncDownload_Frame();

	if (!isDedicated)
	{
		NET_PortPingProbe_Frame();
		CL_LocDownload_Frame();
		CL_Translate_Frame();
		M_DownloadMods_Frame();

		if (cl.sendprespawn)
		{
			if (CL_CheckDownloads())
			{
				if (CL_LoadCSProgs() &&
					CL_QueueClientStringCommand("prespawn"))
				{
					cl.sendprespawn = false;
					vid.recalc_refdef = true;
					CL_ConnectTimingMark("prespawn sent (precache done)");
					if (cl_csqcstatus.announce)	// once per load: a retried signon reloads csqc
					{
						if (cl_csqcstatus.loaded)
							Con_Printf("CSQC loaded: %s (%u KB, %s)\n", cl_csqcstatus.file,
								(cl_csqcstatus.size + 1023) / 1024, cl_csqcstatus.state);
						else
							Con_Printf("CSQC %s\n", cl_csqcstatus.state);
						cl_csqcstatus.announce = false;
					}
				}
			}
			else if (!cls.message.cursize)
				MSG_WriteByte (&cls.message, clc_nop);
		}

		if (cl_lowlatency.value > 0 && !sv.active && !cls.demoplayback && cls.state == ca_connected)
		{
			FRAMECAPTURE_BEGIN (FC_NET);
			CL_ReadFromServerPackets (true, true);
			FRAMECAPTURE_END ();
			read_before_send = true;
		}

		if (cl_lowlatency.value > 0 && cls.state == ca_connected && cls.signon == SIGNONS &&
			!cls.demoplayback && !cl.paused && key_dest == key_game &&
			host_net_accumtime >= host_netinterval &&
			(Sys_HasPendingInput () || IN_HasPendingEvents ()))
		{
			FRAMECAPTURE_BEGIN (FC_INPUT);
			IN_PollPendingEvents ();
			FRAMECAPTURE_END ();
			FRAMECAPTURE_BEGIN (FC_COMMANDS);
			Cbuf_Execute ();
			FRAMECAPTURE_END ();
		}

		remote_wakeup = Host_RemoteNetWakeupActive ();
		FRAMECAPTURE_BEGIN (FC_INPUT);
		Host_AccumulateInput (remote_wakeup);
		FRAMECAPTURE_END ();
	}

	/* A local client signing on would wait for the next tick at every round
	 * trip. Between ticks, exchange its messages only (no physics, QuakeC
	 * frame or time advance) so the simulation keeps its normal tick budget. */
	signon_steps = !isDedicated && Host_LocalSignon () && Host_SignonStepsAllowed ();

	//Run the server+networking (client->server->client), at a different rate from everything else
	if (host_net_accumtime < host_netinterval && signon_steps)
	{
		FRAMECAPTURE_BEGIN (FC_SERVER);
		CL_SendCmd ();
		PR_SwitchQCVM(&sv.qcvm);
		SV_RunClientMessages ();
		SV_SendClientMessages ();
		SV_ClearDatagram ();
		PR_SwitchQCVM(NULL);
		FRAMECAPTURE_END ();
	}
	else if (host_net_accumtime < host_netinterval && SV_NeedsSignonPump ())
	{
		FRAMECAPTURE_BEGIN (FC_SERVER);
		PR_SwitchQCVM(&sv.qcvm);
		SV_RunSignonClientMessages ();
		if (sv.active)
			SV_SendSignonMessages ();
		PR_SwitchQCVM(NULL);
		FRAMECAPTURE_END ();
	}
	else if (host_net_accumtime >= host_netinterval)
	{
		float realframetime = host_frametime;
		if (host_netinterval)
		{
			if (remote_wakeup)
			{
				host_net_accumtime -= host_netinterval;
				if (host_net_accumtime >= host_netinterval)
					host_net_accumtime = fmod (host_net_accumtime, host_netinterval);
				host_frametime = host_netinterval;
			}
			else
			{
				host_frametime = q_max(host_net_accumtime, host_netinterval);
				host_net_accumtime -= host_frametime;
			}
			if (host_timescale.value > 0)
				host_frametime *= host_timescale.value;
			else if (host_framerate.value)
				host_frametime = host_framerate.value;
		}
		else
			host_net_accumtime -= host_netinterval;
		if (!isDedicated)
		{
			FRAMECAPTURE_BEGIN (FC_NET);
			CL_SendCmd ();
			FRAMECAPTURE_END ();
			if (remote_wakeup)
				Host_ApplySendPhaseCorrection (realframetime);
		}
		if (sv.active)
		{
			FRAMECAPTURE_BEGIN (FC_SERVER);
			PR_SwitchQCVM(&sv.qcvm);
			Host_ServerFrame ();
			PR_SwitchQCVM(NULL);
			FRAMECAPTURE_END ();
		}
		host_frametime = realframetime;
		Cbuf_Waited();
	}

	if (cl_lowlatency.value > 0 && !sv.active && !cls.demoplayback && cls.state == ca_connected)
	{
		FRAMECAPTURE_BEGIN (FC_NET);
		CL_FlushReliable ();
		FRAMECAPTURE_END ();
	}

	host_time += host_frametime; // woods smoothcam  #smoothcam

	if (cl.qcvm.progs)
	{
		FRAMECAPTURE_BEGIN (FC_CSQC_PHYS);
		PR_SwitchQCVM(&cl.qcvm);
		SV_Physics(cl.time - qcvm->time);
		pr_global_struct->time = cl.time;
		PR_SwitchQCVM(NULL);
		FRAMECAPTURE_END ();
	}

// fetch results from server
	if (cls.state == ca_connected)
	{
		qboolean demo_seek_activity;

		FRAMECAPTURE_BEGIN (FC_NET);
		CL_DemoSeekConsumeFrameActivity();

			// Burn most of this frame parsing demo messages headlessly when a
			// demo seek is active (restart, rewind, forward, marker, frame,
			// time, byte-offset); renders one progress frame after.
		demo_seek_activity = CL_DemoSeekFastPump ();
		if (cls.state == ca_connected)
		{
			if (read_before_send)
				CL_FinishReadFromServer ();
			else
				CL_ReadFromServer ();
		}
		demo_seek_activity |= CL_DemoSeekConsumeFrameActivity();
		FRAMECAPTURE_END ();

		// Seek work can advance cl.time by many seconds in a single host
		// frame. Resync CSQC's qcvm clock only after seek-speed parsing;
		// normal demo playback needs the next frame to see the usual delta.
		if (demo_seek_activity && cls.state == ca_connected && cls.demoplayback && cl.qcvm.progs)
			cl.qcvm.time = cl.time;
		QWatch_Frame(!demo_seek_activity &&
			(cls.demoplayback || !QWatch_LocalPlayerSpectating()) &&
			(cls.demoplayback || cl.viewentity == cl.realviewentity),
			(unsigned int)cl.items);
	}
	else if (!isDedicated)
		QWatch_Frame(false, 0);

// update video
	if (host_speeds.value)
		time1 = Sys_DoubleTime ();

	// Skip the renderer (and particle stepping) while a demo seek is active so
	// the pump can use the full host frame for parsing instead of yielding ~10ms
	// to SCR_UpdateScreen per iteration. Last rendered frame stays on screen
	// until the seek completes, then the next host frame draws the result.
	if (!isDedicated && !CL_DemoSeekActive ())
	{
		Mod_ReloadTextures (); // apply texture mode changes between simulation and drawing
		Mod_ReloadLighting ();
		R_ApplyLightmapSettings ();
		FRAMECAPTURE_BEGIN (FC_INPUT);
		Host_LateInputPoll ();
		FRAMECAPTURE_END ();
		FRAMECAPTURE_BEGIN (FC_DRAW2D);
		SCR_UpdateScreen ();
		FRAMECAPTURE_END ();
		Image_PreloadRelease (); /* startup images no longer needed after the first draw */
		FRAMECAPTURE_BEGIN (FC_PARTICLES);
		CL_RunParticles (); //johnfitz -- seperated from rendering
		FRAMECAPTURE_END ();
		Sbar_PreloadFrame (); // spread 24-bit HUD decoding across post-launch/menu/connection frames
	}

	if (host_speeds.value)
		time2 = Sys_DoubleTime ();

// update audio
	if (!isDedicated)
	{
		FRAMECAPTURE_BEGIN (FC_SOUND);
		S_ApplySettings ();
		BGM_Update();	// adds music raw samples and/or advances midi driver
		if (cl.listener_defined)
		{
			cl.listener_defined = false;
			S_Update (cl.listener_origin, cl.listener_axis[0], cl.listener_axis[1], cl.listener_axis[2]);
		}
		else if (cls.signon == SIGNONS)
			S_Update (r_origin, vpn, vright, vup);
		else
			S_Update (vec3_origin, vec3_origin, vec3_origin, vec3_origin);
		FRAMECAPTURE_END ();
		CL_DecayLights ();

		CDAudio_Update();
		UpdateWindowTitle(); // github.com/andrei-drexler/ironwail (Show game summary in window title)
		Host_UpdateDockBadge(); // woods -- show download progress in the platform shell UI
		Host_UpdateDockPlayers(); // woods #playerbadge
		JumpList_Frame();		// Windows taskbar button's servers and mods
		Mapshot_Frame();		// completes lookups before presence reads the result
		Discord_Frame();		// dispatch alerts and update presence after mapshot results
		M_Setup_Frame();		// restore camera and colors if Setup was left without its Back key
		M_SettingsUndo_Frame();	// after this frame's key events, so the snapshot predates any menu change
	}

	if (host_speeds.value)
	{
		pass1 = (time1 - time3)*1000;
		time3 = Sys_DoubleTime ();
		pass2 = (time2 - time1)*1000;
		pass3 = (time3 - time2)*1000;
		Con_Printf ("%3i tot %3i server %3i gfx %3i snd\n",
					pass1+pass2+pass3, pass1, pass2, pass3);
	}

	if (netfps_probe.active)
		netfps_probe.last_work_dt = Sys_DoubleTime () - host_framestart;

	host_framecount++;
	FrameCapture_FrameEnd ();

}

void Host_Frame (double time)
{
	double	time1, time2;
	static double	timetotal;
	static int		timecount;
	int		i, c, m;

	if (!serverprofile.value)
	{
		_Host_Frame (time);
		return;
	}

	time1 = Sys_DoubleTime ();
	_Host_Frame (time);
	time2 = Sys_DoubleTime ();

	timetotal += time2 - time1;
	timecount++;

	if (timecount < 1000)
		return;

	m = timetotal*1000/timecount;
	timecount = 0;
	timetotal = 0;
	c = 0;
	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active)
			c++;
	}

	Con_Printf ("serverprofile: %2i clients %2i msec\n",  c,  m);
}

/*
====================
Host_Init
====================
*/
void Host_Init (void)
{
	extern void LOC_PQ_Init (void);    // rook / woods #pqteam (added PQ to name)

	Con_InitThreadPrints ();	// dedicated servers too, which skip Con_Init

	srand((unsigned)time(NULL)); // woods -- initialization to for randomization

	if (standard_quake)
		minimum_memory = MINIMUM_MEMORY;
	else	minimum_memory = MINIMUM_MEMORY_LEVELPAK;

	if (COM_CheckParm ("-minmemory"))
		host_parms->memsize = q_min (host_parms->memsize, minimum_memory); // the heap is already allocated

	if (host_parms->memsize < minimum_memory)
		Sys_Error ("Only %4.1f megs of memory available, can't execute game", host_parms->memsize / (float)0x100000);

	Memory_Init (host_parms->membase, host_parms->memsize);
	Cbuf_Init ();
	Cmd_Init ();
	LOG_Init (host_parms);
	Cvar_Init (); //johnfitz
	COM_Init ();
	COM_InitFilesystem ();
	Host_InitLocal ();
	Desc_Init ();
	CvarHist_Init (); // woods #cvarhistory
	W_LoadWadFile (); //johnfitz -- filename is now hard-coded for honesty
	if (cls.state != ca_dedicated)
	{
		Key_Init ();
		Con_Init ();
	}
	else // woods #serverhistory
	{
		History_Init();
	}
	PR_Init ();
	Mod_Init ();
	NET_Init ();
	if (cls.state != ca_dedicated)
		NET_HostnameCache_Init();
	SV_Init ();
	URI_Init(); // woods #uri

	if (cls.state != ca_dedicated)
		LOC_PQ_Init (); // rook / woods #pqteam (added PQ to name)
	if (cls.state != ca_dedicated)
		IPLog_Init ();		// JPG 1.05 - ip address logging // woods #iplog
	if (cls.state != ca_dedicated)
		FMod_Init ();

#ifdef QSS_DATE	//avoid non-determinism.
	Con_Printf ("Exe: " ENGINE_NAME_AND_VER "\n");
#else
	Con_Printf ("Exe: " __TIME__ " " __DATE__ "\n");
#endif
	Con_Printf ("%4.1f megabyte heap\n", host_parms->memsize/ (1024*1024.0));

	if (cls.state != ca_dedicated)
	{
		size_t colormap_len;

		host_colormap = (byte *)COM_LoadHunkFile ("gfx/colormap.lmp", NULL);
		colormap_len = (com_filesize > 0) ? (size_t)com_filesize : 0;
		if (!host_colormap)
			Sys_Error ("Couldn't load gfx/colormap.lmp");
		FMod_CheckModel ("gfx/colormap.lmp", host_colormap, colormap_len);

		V_Init ();
		Chase_Init ();
		S_Init ();
		// Filesystem-backed content lists are built lazily by their first consumer.
		VID_Init ();
		IN_Init ();
		TexMgr_Init (); //johnfitz
		Draw_Init ();
		SCR_Init ();
		R_Init ();
		S_FinishStartup ();
		CDAudio_Init ();
		BGM_Init();
		Sbar_Init ();
		CL_Init ();
		M_Init(); // woods move this up for tab complete system #iwtabcomplete
		M_CheckMods (); // woods #modsmenu (iw)
	}
	else // woods -- map/mod lists initialize lazily on first completion or command use
	{
        CL_InitWebDownloads(false);
	}

	LOC_Init (); // for 2021 rerelease support.

	Hunk_AllocName (0, "-HOST_HUNKLEVEL-");
	host_hunklevel = Hunk_LowMark ();

	host_initialized = true;
	Con_Printf ("\n========= Quake Initialized =========\n\n");
	if (!isDedicated)
		COM_CheckEnginePak ();

	if (Host_Setjmp (host_abortserver) )
		return;			// something bad happened		
	//okay... now we can do stuff that's allowed to Host_Error

	//spike -- create these aliases, because they're useful.
	Cbuf_AddText ("alias startmap_sp \"map start\"\n");
	Cbuf_AddText ("alias startmap_dm \"map start\"\n");

	if (Host_Setjmp (host_abortserver) )
		return;			// don't do the above twice if the following Cbuf_Execute does bad things.

	// Run the marker after the startup scripts, even if an exec uses wait.
	host_startup_config_pending = true;
	if (cls.state != ca_dedicated)
	{
		// enable scr_usekfont (for centerprint word wrapping) in case mg3 is
		// used with original id1 data, whose quake.rc doesn't set it
		Cvar_SetValueQuick (&scr_usekfont, mg3 ? 1.0f : 0.0f); // woods (ironwail) #centerprintwrap
		Cbuf_AddText ("cl_warncmd 0\n");
		if (COM_FileExists("quake.rc", NULL))
			Cbuf_InsertText ("exec quake.rc\nhost_cvar_migrate\n");
//		else if (COM_FileExists("hexen.rc", NULL))
//			Cbuf_InsertText ("exec hexen.rc\n");	//includes a `menu_main` command which screws with quakespasm's normal startup behaviours. just ignore it and do the q2like thing.
		else
			Cbuf_InsertText ("exec default.cfg\nexec config.cfg\nexec autoexec.cfg\nstuffcmds\n");
		Cbuf_AddText ("cl_warncmd 1\n");
	// johnfitz -- in case the vid mode was locked during vid_init, we can unlock it now.
		// note: two leading newlines because the command buffer swallows one of them.
		Cbuf_AddText ("\n\nvid_unlock\n");
		Cbuf_AddText("namebk\n"); // woods #smartafk lets run a backup name check for AFK leftovers (crash/force quit)
		Cbuf_AddText("__startupconfigdone\nstartup\n"); // woods #onload
	}

	if (cls.state == ca_dedicated)
	{
		Cbuf_AddText ("cl_warncmd 0\n");
		Cbuf_AddText ("exec default.cfg\n");	//spike -- someone decided that quake.rc shouldn't be execed on dedicated servers, but that means you'll get bad defaults
		Cbuf_AddText ("cl_warncmd 1\n");
		Cbuf_AddText ("exec server.cfg\n");		//spike -- for people who want things explicit.
		Cbuf_AddText ("exec autoexec.cfg\n");
		Cbuf_AddText ("stuffcmds\n__startupconfigdone\n");
		Cbuf_Execute ();
		if (!sv.active)
			Cbuf_AddText ("startmap_dm\n");
	}
}


/*
===============
Host_Shutdown

FIXME: this is a callback from Sys_Quit and Sys_Error.  It would be better
to run quit through here before the final handoff to the sys code.
===============
*/
void Host_Shutdown(void)
{
	static qboolean isdown = false;

	if (isdown)
	{
		printf ("recursive shutdown\n");
		return;
	}
	isdown = true;

	FrameCapture_Shutdown (); // saves a capture cut short by quitting

// keep Con_Printf from trying to update the screen
	scr_disabled_for_loading = true;
	if (cls.state != ca_dedicated)
	{
		Host_ClearMessageAlert ();
		VID_BeginShutdown ();
		BGM_Shutdown ();
		CDAudio_Shutdown ();
		S_BeginShutdown ();
	}
	Image_PreloadRelease ();
	NET_CancelWebRequests(); // also covers Sys_Error and quit paths that skip Host_Quit_f
	NET_CancelServerQueries();
	CL_Translate_Shutdown();
	Discord_Shutdown(); // joins curl workers before NET_Shutdown cleans up libcurl
	Mapshot_Shutdown();
	SCR_Shutdown();
	Clipboard_Shutdown(); // after screenshot jobs drain, before video goes away
	CL_Demo_Shutdown();

	QWatch_Shutdown();

	SV_CleanupTimer(); // woods #svtimer

	Host_WriteConfiguration ();

	M_DownloadMods_Shutdown();

	CL_AsyncDownload_Shutdown();

	URI_Shutdown(); // woods #uri -- shutdown async URI subsystem early to stop worker before network teardown

	Host_ShutdownSave ();

	Host_BackupConfiguration (); // woods #cfgbackup

	IPLog_WriteLog ();	// JPG 1.05 - ip loggging  // woods #iplog

	COM_RemoveDownloadTempFiles();

	NET_HostnameCache_Shutdown();
	NET_Shutdown ();

	Con_FlushThreadPrints ();	// the workers have been joined, and the log is still open

	if (cls.state != ca_dedicated)
	{
		TexMgr_Shutdown();
		if (con_initialized)
			History_Shutdown ();
		S_Shutdown ();
		Cache_Shutdown ();
		IN_Shutdown ();
		R_GrassShutdown();
		VID_Shutdown();
	}
	else // woods #serverhistory
	{
		Cache_Shutdown ();
		History_Shutdown();
	}

	LOG_Close ();

	LOC_Shutdown ();
}
