/*
Copyright (C) 2026 QSS-M contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
framecapture.c -- per-frame CPU timings, kept in memory  // woods #framecapture

Average fps hides spikes, and printing or writing every frame causes them. This
records each frame to a buffer allocated up front, and a worker summarizes and
saves it once the capture is over. Misc/performance/framecapture_compare.py compares
the saved files.

The idea comes from ezQuake-TF, credit to ezh-HaMMeR
https://github.com/ezh-HaMMeR/ezquake-tf/commit/b0c2f1aa46479d028c531f5bc5870d7f88d7e6f5
*/

#include "quakedef.h"
#include "framecapture.h"
#include <time.h>

#define FC_DEFAULT_SECONDS	30
#define FC_MAX_SECONDS		600
#define FC_ROWS_PER_SECOND	4000
#define FC_DEMO_ROWS		(1 << 18)	// an hour of a 72 fps demo
#define FC_MAX_ROWS			(1 << 20)
#define FC_MAX_DEPTH		16
#define FC_SLOWEST			3			// frames listed in the summary

enum
{
	FC_LOADING		= 1,	// signing on, or behind the loading plaque
	FC_CONSOLE		= 2,	// console, menu or chat open
	FC_UNFOCUSED	= 4,
	FC_HIDDEN		= 8,	// minimized or covered, so nothing was drawn
	FC_PAUSED		= 16,
};

typedef struct
{
	uint64_t	start;		// ns
	float		interval;	// ms until the next frame started; the stages add up to this
	float		stages[FC_NUMSTAGES];
	float		cltime;
	float		org[3], angles[2];
	int			brushpolys, aliaspolys, lightmaps;
	uint16_t	rejected;	// wakeups before the next frame was due
	uint8_t		flags;
	uint8_t		mark;		// stays at 255 once it gets there
} fc_row_t;

static const char *const fc_stage_names[FC_NUMSTAGES] =
{
	"other", "input", "commands", "net", "server", "csqc_phys", "csqc_draw",
	"view3d", "draw2d", "swap", "fence", "particles", "sound", "limiter", "throttle"
};

qboolean framecapture_active;

static enum { FC_IDLE, FC_WAITING, FC_RECORDING, FC_SAVING } fc_state;
static qboolean		fc_timedemo;		// records a timedemo from start to end
static qboolean		fc_stop;
static fc_row_t		*fc_rows;
static int			fc_numrows, fc_maxrows;
static double		fc_seconds;
static uint64_t		fc_begin;
static uint8_t		fc_mark;

static uint64_t		fc_last;			// when the clock was last charged
static uint64_t		fc_accum[FC_NUMSTAGES];
static fc_stage_t	fc_stack[FC_MAX_DEPTH];
static int			fc_depth;			// can pass FC_MAX_DEPTH, which charges the deepest stored stage

static fc_row_t		fc_row;				// the frame being recorded
static qboolean		fc_inrow;
static int			fc_polys[3];		// render counters when it started

static SDL_Thread	*fc_thread;
static SDL_AtomicInt fc_saved;			// the worker is done with everything here
static char			fc_header[1024];
static char			fc_map[MAX_QPATH];		// the first one, as a timedemo starts before its map has loaded
static char			fc_path[MAX_OSPATH];	// without the extension
static char			fc_report[4096];

/*
=============
Stage clock
=============
*/
static uint64_t FrameCapture_Charge (void)
{
	uint64_t now = SDL_GetTicksNS ();
	fc_accum[fc_stack[q_min (fc_depth, FC_MAX_DEPTH - 1)]] += now - fc_last;
	fc_last = now;
	return now;
}

void FrameCapture_Push (fc_stage_t stage)
{
	FrameCapture_Charge ();
	if (++fc_depth < FC_MAX_DEPTH)
		fc_stack[fc_depth] = stage;
}

void FrameCapture_Pop (void)
{
	FrameCapture_Charge ();
	if (fc_depth > 0)
		fc_depth--;
}

static void FrameCapture_SetBase (fc_stage_t stage)
{
	FrameCapture_Charge ();
	fc_depth = 0;
	fc_stack[0] = stage;
}

void FrameCapture_Unwind (void)
{
	if (framecapture_active)
		FrameCapture_SetBase (FC_OTHER);
}

/*
=============
Rows
=============
*/
static int FrameCapture_Flags (void)
{
	int flags = 0;

	if (cls.state != ca_connected || cls.signon != SIGNONS || scr_disabled_for_loading)
		flags |= FC_LOADING;
	if (key_dest != key_game)
		flags |= FC_CONSOLE;
	if (!VID_HasInputFocus ())
		flags |= FC_UNFOCUSED;
	if (scr_skipupdate)
		flags |= FC_HIDDEN;
	if (cl.paused)
		flags |= FC_PAUSED;
	return flags;
}

static void FrameCapture_Polys (int *polys)
{
	polys[0] = rs_brushpolys;
	polys[1] = rs_aliaspolys;
	polys[2] = rs_dynamiclightmaps;
}

// The counters run on forever and wrap around, unless r_speeds resets them for
// every 3D view.
static int FrameCapture_PolyDelta (int now, int before)
{
	return r_speeds.value ? now : (int)((unsigned int)now - (unsigned int)before);
}

static void FrameCapture_OpenRow (uint64_t now)
{
	memset (&fc_row, 0, sizeof(fc_row));
	memset (fc_accum, 0, sizeof(fc_accum));
	fc_row.start = now;
	fc_row.flags = (uint8_t)FrameCapture_Flags ();
	if (!fc_map[0] && !(fc_row.flags & FC_LOADING))
		q_strlcpy (fc_map, cl.mapname, sizeof(fc_map));
	FrameCapture_Polys (fc_polys);
	fc_inrow = true;
}

static void FrameCapture_CloseRow (uint64_t now)
{
	int i, polys[3];

	FrameCapture_Polys (polys);
	fc_row.interval = (float)((now - fc_row.start) * 1e-6);
	for (i = 0; i < FC_NUMSTAGES; i++)
		fc_row.stages[i] = (float)(fc_accum[i] * 1e-6);
	fc_row.brushpolys = FrameCapture_PolyDelta (polys[0], fc_polys[0]);
	fc_row.aliaspolys = FrameCapture_PolyDelta (polys[1], fc_polys[1]);
	fc_row.lightmaps = FrameCapture_PolyDelta (polys[2], fc_polys[2]);
	fc_row.flags |= (uint8_t)FrameCapture_Flags ();	// the frame that finishes a load starts out loading
	fc_row.mark = fc_mark;
	fc_rows[fc_numrows++] = fc_row;
	fc_inrow = false;
}

/*
=============
Report

Sorting and writing a long capture takes seconds, so a worker does it. From
FrameCapture_Finish until fc_saved is set, the worker owns the rows and the
report, and the main thread only waits.
=============
*/
static void FrameCapture_Add (const char *fmt, ...) FUNC_PRINTF(1,2);
static void FrameCapture_Add (const char *fmt, ...)
{
	size_t len = strlen (fc_report);
	va_list args;

	va_start (args, fmt);
	q_vsnprintf (fc_report + len, sizeof(fc_report) - len, fmt, args);
	va_end (args);
}

static int FrameCapture_CompareFloat (const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}

static float FrameCapture_Percentile (const float *sorted, int count, double p)
{
	int i = (int)ceil (p * count) - 1;	// nearest rank
	return sorted[CLAMP (0, i, count - 1)];
}

static qboolean FrameCapture_Counts (const fc_row_t *row)
{
	// a timedemo runs the same whatever has focus, but draws nothing while hidden
	return !(row->flags & (fc_timedemo ? FC_LOADING|FC_HIDDEN : 0xff));
}

static void FrameCapture_Summary (void)
{
	float *sorted;
	double total = 0, sums[FC_NUMSTAGES] = {0}, slowsums[FC_NUMSTAGES] = {0};
	float p50, p95, p99, p999, slow;
	int i, j, s, count = 0, numslow = 0, slowest[FC_SLOWEST];

	sorted = (float *) malloc (fc_numrows * sizeof(*sorted));
	if (!sorted)
		return;

	for (j = 0; j < FC_SLOWEST; j++)
		slowest[j] = -1;
	for (i = 0; i < fc_numrows; i++)
	{
		int at = i;
		if (!FrameCapture_Counts (&fc_rows[i]))
			continue;
		sorted[count++] = fc_rows[i].interval;
		total += fc_rows[i].interval;
		for (s = 0; s < FC_NUMSTAGES; s++)
			sums[s] += fc_rows[i].stages[s];
		for (j = 0; j < FC_SLOWEST; j++)
		{
			if (slowest[j] < 0 || fc_rows[at].interval > fc_rows[slowest[j]].interval)
			{
				int swap = slowest[j];
				slowest[j] = at;
				if (swap < 0)
					break;
				at = swap;
			}
		}
	}
	if (!count)
	{
		FrameCapture_Add ("framecapture: no frames in the game to summarize\n");
		free (sorted);
		return;
	}

	qsort (sorted, count, sizeof(*sorted), FrameCapture_CompareFloat);
	p50 = FrameCapture_Percentile (sorted, count, 0.5);
	p95 = FrameCapture_Percentile (sorted, count, 0.95);
	p99 = FrameCapture_Percentile (sorted, count, 0.99);
	p999 = FrameCapture_Percentile (sorted, count, 0.999);
	slow = p99;

	FrameCapture_Add ("\n%i frames in %.1f seconds, %.1f fps\n", count, total / 1000, total > 0 ? count * 1000 / total : 0);
	if (count != fc_numrows)
		FrameCapture_Add ("%i more left out (loading, in a menu or unfocused)\n", fc_numrows - count);
	FrameCapture_Add ("frame ms: p50 %.2f  p95 %.2f  p99 %.2f  p99.9 %.2f  max %.2f\n", p50, p95, p99, p999, sorted[count - 1]);

	for (i = 0; i < fc_numrows; i++)
	{
		if (!FrameCapture_Counts (&fc_rows[i]) || fc_rows[i].interval < slow)
			continue;
		numslow++;
		for (s = 0; s < FC_NUMSTAGES; s++)
			slowsums[s] += fc_rows[i].stages[s];
	}

	FrameCapture_Add ("\nstage ms       avg      p99  slowest 1%%\n");
	for (s = 0; s < FC_NUMSTAGES; s++)
	{
		if (!sums[s])
			continue;
		for (i = j = 0; i < fc_numrows; i++)
			if (FrameCapture_Counts (&fc_rows[i]))
				sorted[j++] = fc_rows[i].stages[s];
		qsort (sorted, count, sizeof(*sorted), FrameCapture_CompareFloat);
		FrameCapture_Add ("%-9s %8.3f %8.3f    %8.3f\n", fc_stage_names[s], sums[s] / count,
			FrameCapture_Percentile (sorted, count, 0.99), slowsums[s] / numslow);
	}

	FrameCapture_Add ("\nslowest frames\n");
	for (j = 0; j < FC_SLOWEST && slowest[j] >= 0; j++)
	{
		const fc_row_t *row = &fc_rows[slowest[j]];
		int most = 0;
		for (s = 1; s < FC_NUMSTAGES; s++)
			if (row->stages[s] > row->stages[most])
				most = s;
		FrameCapture_Add ("%.2f ms at %.2f s, %s %.2f ms\n", row->interval, (row->start - fc_begin) * 1e-9,
			fc_stage_names[most], row->stages[most]);
	}
	free (sorted);
}

static FILE *FrameCapture_OpenFile (char *path, size_t pathsize)
{
	FILE *f;
	int n;

	for (n = 1; n < 100; n++)
	{
		if (n == 1)
			q_snprintf (path, pathsize, "%s.csv", fc_path);
		else
			q_snprintf (path, pathsize, "%s-%d.csv", fc_path, n);
		f = fopen (path, "rb");
		if (!f)
			return fopen (path, "wb");
		fclose (f);
	}
	return NULL;
}

static void FrameCapture_Save (void)
{
	char path[MAX_OSPATH];
	FILE *f = FrameCapture_OpenFile (path, sizeof(path));
	qboolean failed;
	int i, s;

	if (!f)
	{
		FrameCapture_Add ("framecapture: couldn't write %s\n", path);
		return;
	}

	fprintf (f, "# framecapture 1 %s\n", fc_timedemo ? "timedemo" : "live");
	fprintf (f, "%s# map: %s\n", fc_header, fc_map);
	fprintf (f, "# CPU times in ms. interval is how long until the next frame started, and the stages add up to it.\n");
	fprintf (f, "# flags: 1 loading, 2 console or menu, 4 unfocused, 8 hidden, 16 paused\n");
	fprintf (f, "frame,time_s,interval");
	for (s = 0; s < FC_NUMSTAGES; s++)
		fprintf (f, ",%s", fc_stage_names[s]);
	fprintf (f, ",cltime,x,y,z,pitch,yaw,brushpolys,aliaspolys,lightmaps,rejected,flags,mark\n");
	for (i = 0; i < fc_numrows; i++)
	{
		const fc_row_t *r = &fc_rows[i];
		fprintf (f, "%i,%.6f,%.4f", i, (r->start - fc_begin) * 1e-9, r->interval);
		for (s = 0; s < FC_NUMSTAGES; s++)
			fprintf (f, ",%.4f", r->stages[s]);
		fprintf (f, ",%.4f,%.1f,%.1f,%.1f,%.1f,%.1f,%i,%i,%i,%u,%u,%u\n", r->cltime, r->org[0], r->org[1], r->org[2],
			r->angles[0], r->angles[1], r->brushpolys, r->aliaspolys, r->lightmaps, r->rejected, r->flags, r->mark);
	}
	failed = ferror (f) != 0;
	if (fclose (f))
		failed = true;
	FrameCapture_Add ("\nframecapture: %s %s\n", failed ? "couldn't write all of" : "wrote", path);
}

static int FrameCapture_Worker (void *unused)
{
	(void)unused;
	SDL_SetCurrentThreadPriority (SDL_THREAD_PRIORITY_LOW);
	FrameCapture_Summary ();
	FrameCapture_Save ();
	free (fc_rows);
	SDL_SetAtomicInt (&fc_saved, 1);
	return 0;
}

static void FrameCapture_Free (void)
{
	framecapture_active = false;
	fc_state = FC_IDLE;
	fc_inrow = false;
	free (fc_rows);
	fc_rows = NULL;
}

// Prints the worker's report if it's done, or once it is.
static void FrameCapture_Collect (qboolean wait)
{
	if (!wait && !SDL_GetAtomicInt (&fc_saved))
		return;
	if (fc_thread)
		SDL_WaitThread (fc_thread, NULL);
	fc_thread = NULL;
	fc_rows = NULL;	// the worker freed them
	fc_state = FC_IDLE;
	Con_SafePrintf ("%s", fc_report);
}

static void FrameCapture_Finish (void)
{
	char stamp[32];
	time_t t = time (NULL);
	struct tm *lt = localtime (&t);

	if (!fc_numrows)
	{
		FrameCapture_Free ();
		Con_Printf ("framecapture: nothing was recorded\n");
		return;
	}
	framecapture_active = false;
	fc_inrow = false;
	fc_state = FC_SAVING;

	// both can change before the worker gets to them
	if (!lt || !strftime (stamp, sizeof(stamp), "%Y%m%d-%H%M%S", lt))
		q_strlcpy (stamp, "unknown", sizeof(stamp));
	q_snprintf (fc_path, sizeof(fc_path), "%s/framecapture-%s", com_gamedir, stamp);

	fc_report[0] = 0;
	if (fc_numrows == fc_maxrows)
		FrameCapture_Add ("framecapture: stopped early, the buffer is full\n");
	SDL_SetAtomicInt (&fc_saved, 0);
	fc_thread = SDL_CreateThread (FrameCapture_Worker, "FrameCapture", NULL);
	if (!fc_thread)
	{
		FrameCapture_Worker (NULL);
		FrameCapture_Collect (true);
	}
}

/*
=============
What was measured, for telling files apart
=============
*/
static void FrameCapture_Header (void)
{
	static const char *const settings[] =
	{
		"vid_vsync", "gl_finish", "host_maxfps", "sys_throttle", "cl_lowlatency", "r_scale", "vid_fsaa", "r_speeds"
	};
	char exe[MAX_OSPATH], built[32] = "unknown";
	const char *demo = cls.demofilename[0] ? cls.demofilename : cls.demoname;
	SDL_PathInfo info;
	size_t i, len;

	// __DATE__ only tells when this file was last compiled
	if (Sys_GetExecutablePath (exe, sizeof(exe)) && SDL_GetPathInfo (exe, &info))
	{
		time_t t = (time_t)SDL_NS_TO_SECONDS (info.modify_time);
		struct tm *lt = localtime (&t);
		if (!lt || !strftime (built, sizeof(built), "%Y-%m-%d %H:%M:%S", lt))
			q_strlcpy (built, "unknown", sizeof(built));
	}

	q_snprintf (fc_header, sizeof(fc_header),
		"# engine: " ENGINE_NAME_AND_VER "\n# executable: %s\n# renderer: %s\n# demo: %s\n# resolution: %ix%i\n",
		built, VID_GetRendererName (), cls.demoplayback ? demo : "", vid.width, vid.height);
	for (i = 0; i < countof(settings); i++)
	{
		len = strlen (fc_header);
		q_snprintf (fc_header + len, sizeof(fc_header) - len, "# %s: %s\n", settings[i], Cvar_VariableString (settings[i]));
	}
}

/*
=============
Frame hooks
=============
*/
void FrameCapture_FrameStart (void)
{
	uint64_t now;

	if (fc_state == FC_IDLE)
		return;

	if (fc_state == FC_SAVING)
	{
		FrameCapture_Collect (false);
		return;
	}

	if (fc_state == FC_WAITING)
	{
		if (fc_stop || (fc_timedemo && !cls.timedemo))
		{
			Con_Printf ("framecapture: canceled\n");
			FrameCapture_Free ();
			return;
		}
		if (!fc_timedemo && (FrameCapture_Flags () & (FC_LOADING|FC_CONSOLE)))
			return;
		FrameCapture_Header ();
		fc_state = FC_RECORDING;
		fc_depth = 0;
		fc_stack[0] = FC_OTHER;
		fc_begin = fc_last = SDL_GetTicksNS ();
		framecapture_active = true;
		FrameCapture_OpenRow (fc_begin);
		return;
	}

	FrameCapture_SetBase (FC_OTHER);
	now = fc_last;
	// the last frame of a timedemo only finds out that the demo is over
	if (fc_inrow && !(fc_timedemo && !cls.timedemo))
		FrameCapture_CloseRow (now);
	if (fc_stop || fc_numrows == fc_maxrows ||
		(fc_timedemo ? !cls.timedemo : (now - fc_begin) * 1e-9 >= fc_seconds))
	{
		FrameCapture_Finish ();
		return;
	}
	FrameCapture_OpenRow (now);
}

void FrameCapture_FrameEnd (void)
{
	if (!framecapture_active)
		return;
	fc_row.cltime = (float)cl.time;
	VectorCopy (r_refdef.vieworg, fc_row.org);
	fc_row.angles[0] = r_refdef.viewangles[PITCH];
	fc_row.angles[1] = r_refdef.viewangles[YAW];
	FrameCapture_SetBase (FC_LIMITER);
}

void FrameCapture_FrameRejected (void)
{
	if (framecapture_active && fc_row.rejected < UINT16_MAX)
		fc_row.rejected++;
}

/*
=============
Command
=============
*/
static void FrameCapture_Usage (void)
{
	Con_Printf ("usage: framecapture [seconds]         record every frame's timings (default %i, up to %i)\n", FC_DEFAULT_SECONDS, FC_MAX_SECONDS);
	Con_Printf ("       framecapture timedemo <demo>   record a whole timedemo\n");
	Con_Printf ("       framecapture mark              tag the frames from here on, to find a stutter you felt\n");
	Con_Printf ("       framecapture stop              finish early\n");
}

static void FrameCapture_f (void)
{
	const char *arg = Cmd_Argc () > 1 ? Cmd_Argv (1) : "";
	qboolean timedemo = !q_strcasecmp (arg, "timedemo") && Cmd_Argc () == 3;
	double seconds = FC_DEFAULT_SECONDS;
	int maxrows = FC_DEMO_ROWS;
	size_t size;

	if (Cmd_IsUntrusted ()) // woods #remotecmd
	{
		Con_Printf ("framecapture: blocked a command from the server\n");
		return;
	}
	if (!q_strcasecmp (arg, "stop") || !q_strcasecmp (arg, "mark"))
	{
		if (fc_state == FC_IDLE || fc_state == FC_SAVING)
			Con_Printf ("framecapture: not recording\n");
		else if (!q_strcasecmp (arg, "stop"))
			fc_stop = true;	// at the next frame, as stages are open here
		else if (fc_state == FC_RECORDING && fc_mark < UINT8_MAX)
			fc_mark++;
		return;
	}
	if (!timedemo)
	{
		if (Cmd_Argc () == 2)
			seconds = Q_atof (arg);
		if (Cmd_Argc () > 2 || !(seconds >= 1 && seconds <= FC_MAX_SECONDS))
		{
			FrameCapture_Usage ();
			return;
		}
		maxrows = q_min ((int)(seconds * FC_ROWS_PER_SECOND), FC_MAX_ROWS);
	}
	if (fc_state == FC_SAVING)
	{
		Con_Printf ("framecapture: still saving the last one\n");
		return;
	}
	if (fc_state != FC_IDLE)
	{
		Con_Printf ("framecapture: already recording, use framecapture stop first\n");
		return;
	}

	size = maxrows * sizeof(*fc_rows);
	fc_rows = (fc_row_t *) malloc (size);
	if (!fc_rows)
	{
		Con_Printf ("framecapture: not enough memory\n");
		return;
	}
	// Touch every page now rather than while recording. Not zeros: a compiler may
	// turn that into a calloc, which leaves the pages untouched.
	memset (fc_rows, 0xff, size);

	fc_maxrows = maxrows;
	fc_numrows = 0;
	fc_seconds = seconds;
	fc_timedemo = timedemo;
	fc_stop = false;
	fc_mark = 0;
	fc_map[0] = 0;
	fc_state = FC_WAITING;
	if (timedemo)
		Cbuf_InsertText (va ("timedemo \"%s\"\n", Cmd_Argv (2)));
	else if (FrameCapture_Flags () & (FC_LOADING|FC_CONSOLE))
		Con_Printf ("framecapture: records %g seconds once you're in the game\n", seconds);
	else
		Con_Printf ("framecapture: recording %g seconds\n", seconds);
}

void FrameCapture_Init (void)
{
	if (!isDedicated)	// draws no frames
		Cmd_AddCommand ("framecapture", FrameCapture_f);
}

void FrameCapture_Shutdown (void)
{
	if (fc_state == FC_RECORDING)
		FrameCapture_Finish ();
	if (fc_state == FC_SAVING)
		FrameCapture_Collect (true);
	FrameCapture_Free ();
}
