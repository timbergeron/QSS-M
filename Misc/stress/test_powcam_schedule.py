"""Run the observer powerup cam's scheduler (#powcam, gl_screen.c) under ASan/UBSan.

Splices the real code from "#define POWCAM_TRANSITION" through SCR_PowcamUpdate
and drives it with CRMod-style //it timers: intro before a respawn, staying up
until the pickup, the outro, pent winning a tie, match pauses, the observer
gate, hand-placed cameras and the automatic camera in a box room.
"""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
screen = (ROOT / 'Quake/gl_screen.c').read_text(encoding='latin-1')
start = screen.index('#define POWCAM_TRANSITION')
end = screen.index('/*\n==============\nSCR_RenderPowcam')
block = screen[start:end]

client = (ROOT / 'Quake/client.h').read_text(encoding='latin-1')
tstart = client.index('\tstruct itemtimer_s // woods #obstimers (FTE)')
tend = client.index('} *itemtimers;', tstart)
timer_struct = client[tstart:tend] + '};'
timer_struct = re.sub(r'struct itemtimer_decal_s \*decal;', 'void *decal;', timer_struct)

source = r'''
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
typedef float vec3_t[3];
typedef int qboolean;
#define true 1
#define false 0
#define PITCH 0
#define YAW 1
#define ROLL 2
#define SIGNONS 4
#define CONTENTS_EMPTY -1
#define CONTENTS_SOLID -2
#define CONTENTS_SKY -6
#define IT_INVULNERABILITY 1048576
#define IT_QUAD 4194304
#define EF_BLUE 64
#define EF_RED 128
#define MAX_SCOREBOARDNAME 32
#define M_PI_DIV_180 (M_PI / 180.0)
#define DEG2RAD(a) ((a) * M_PI_DIV_180)
#define countof(x) (sizeof(x)/sizeof((x)[0]))
#define q_min(a, b) (((a) < (b)) ? (a) : (b))
#define q_max(a, b) (((a) > (b)) ? (a) : (b))
#define CLAMP(_minval, x, _maxval) ((x) < (_minval) ? (_minval) : (x) > (_maxval) ? (_maxval) : (x))
#define VectorCopy(a,b) ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
#define VectorSubtract(a,b,c) ((c)[0]=(a)[0]-(b)[0],(c)[1]=(a)[1]-(b)[1],(c)[2]=(a)[2]-(b)[2])
#define VectorMA(a,s,b,c) ((c)[0]=(a)[0]+(s)*(b)[0],(c)[1]=(a)[1]+(s)*(b)[1],(c)[2]=(a)[2]+(s)*(b)[2])
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define VectorCompare(a,b) ((a)[0]==(b)[0]&&(a)[1]==(b)[1]&&(a)[2]==(b)[2])
static float VectorLength (const float *v) { return sqrtf (DotProduct (v, v)); }
static float anglemod (float a) { a = fmodf (a, 360); return a < 0 ? a + 360 : a; }
#define q_strcasecmp strcasecmp
static size_t q_strlcpy (char *d, const char *s, size_t n) { snprintf (d, n, "%s", s); return strlen (s); }
typedef struct { float value; } cvar_t;
typedef struct { int x, y, width, height; } vrect_t;
typedef struct { int contents; } mleaf_t;
typedef struct { int dummy; } qmodel_t;
typedef struct { const char *name; } model_name_t;
typedef struct { struct { const char *name; } *model; double msgtime; vec3_t origin; int effects; } entity_t;
typedef struct { vec3_t origin; float time; int items; } teaminfo_t;
typedef struct { char name[32]; char userinfo[64]; teaminfo_t tinfo; } scoreboard_t;
''' + timer_struct + r'''
static struct {
	double time, mtime[2];
	qmodel_t *worldmodel;
	char mapname[64], serverinfo[32];
	struct itemtimer_s *itemtimers;
	scoreboard_t scores[4];
	entity_t entities[8];
	int maxclients, num_entities, intermission, matchinp, notobserver, paused, realviewentity;
	double match_pause_time;
} cl;
static struct { int signon, demoplayback; float demospeed; } cls;
static qboolean qeintermission, crxintermission;
static cvar_t scr_powcam = {1}, scr_powcam_intro = {5}, scr_powcam_outro = {3.5f}, scr_powcam_size = {0.25f};
static qmodel_t world_a, world_b;
/* serverinfo is just the playmode here; userinfo is "key=value" for one key */
static const char *Info_GetKey (const char *info, const char *key, char *out, size_t size)
{
	const char *eq = strchr (info, '=');
	if (!strcmp (key, "playmode"))
		snprintf (out, size, "%s", info);
	else if (eq && !strncmp (info, key, eq - info) && strlen (key) == (size_t)(eq - info))
		snprintf (out, size, "%s", eq + 1);
	else
		out[0] = 0;
	return out;
}
static const char *CL_GetSafeUserinfoForClientSlot (int playernum)
{
	return playernum >= 0 && playernum < cl.maxclients ? cl.scores[playernum].userinfo : "";
}
/* a 512-unit box room centred on the origin, floor at 0 */
static int blocked_camera;
static int solid (const float *p)
{
	float x = p[0], y = p[1];
	if (cl.worldmodel == &world_b)
	{
		x -= 952;
		y -= 296; /* a valid room containing the hand-placed dm3 camera */
		if (blocked_camera == 1 && x > 20 && x < 48 && y > 8 && y < 32 && p[2] > 80 && p[2] < 110)
			return 1;
		if (blocked_camera == 2 && x > 13 && x < 20 && y > 6 && y < 14 && p[2] > 65 && p[2] < 85)
			return 1;
	}
	return fabsf (x) > 256 || fabsf (y) > 256 || p[2] < 0 || p[2] > 256;
}
static mleaf_t leaf_solid = {CONTENTS_SOLID}, leaf_empty = {CONTENTS_EMPTY};
static mleaf_t *Mod_PointInLeaf (const float *p, qmodel_t *m) { (void)m; return solid (p) ? &leaf_solid : &leaf_empty; }
static void TraceLine (vec3_t start, vec3_t end, float pushoff, vec3_t impact)
{
	int i;
	(void)pushoff;
	for (i = 0; i <= 256; i++)
	{
		vec3_t p;
		float f = i / 256.0f;
		p[0] = start[0] + (end[0] - start[0]) * f;
		p[1] = start[1] + (end[1] - start[1]) * f;
		p[2] = start[2] + (end[2] - start[2]) * f;
		if (solid (p))
		{
			f = (i - 1) / 256.0f;
			impact[0] = start[0] + (end[0] - start[0]) * f;
			impact[1] = start[1] + (end[1] - start[1]) * f;
			impact[2] = start[2] + (end[2] - start[2]) * f;
			return;
		}
	}
	VectorCopy (end, impact);
}
''' + block + r'''
static struct itemtimer_s quad, pent;
static void it (struct itemtimer_s *t, const char *name, int ent, float x, float y, float z, double now, float duration)
{
	t->timername = (char *)name;
	t->entnum = ent;
	t->origin[0] = x; t->origin[1] = y; t->origin[2] = z;
	t->start = now;
	t->duration = duration;
	t->end = now + duration;
}
static int shown (double now) { cl.time = now; return SCR_PowcamUpdate () != NULL; }
#define CHECK(c) do { if (!(c)) { printf ("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main (void)
{
	cls.signon = SIGNONS;
	cl.worldmodel = &world_a;
	cl.maxclients = 4;
	cl.realviewentity = 1;
	strcpy (cl.scores[0].userinfo, "*observer=eyecam");
	cl.num_entities = 8;
	strcpy (cl.mapname, "boxroom");
	strcpy (cl.serverinfo, "pickup");
	strcpy (cl.scores[1].name, "griffin");

	/* quad taken at 10: respawns at 70, cam from 65 until the next pickup */
	it (&quad, "quad", 5, 0, 0, 0, 10, 60);
	cl.itemtimers = &quad;
	CHECK (!shown (60));
	CHECK (powcam.start == 65);
	CHECK (shown (65));
	CHECK (shown (69.9) && powcam.end >= POWCAM_NONE);
	CHECK (shown (75));	/* spawned, nobody took it yet: stays up */
	CHECK (!powcam.camera.handplaced && powcam.camera.ok);
	{	/* automatic camera: inside the room, looking down and back at the item */
		const float *o = powcam.camera.origin;
		CHECK (!solid (o) && o[2] > 28 && powcam.camera.angles[PITCH] > 0);
		CHECK (sqrtf (o[0] * o[0] + o[1] * o[1] + (o[2] - 28) * (o[2] - 28)) > 100);
	}

	/* griffin takes it at 80: outro until 83.5, then the next window opens at 135 */
	cl.scores[1].tinfo.time = 1000;
	cl.scores[1].tinfo.items = IT_QUAD;
	cl.scores[1].tinfo.origin[2] = 30;
	it (&quad, "quad", 5, 0, 0, 0, 80, 60);
	CHECK (shown (80.1) && powcam.end == 83.5);
	CHECK (!strcmp (powcam.holder, "griffin"));
	CHECK (shown (83.4));
	CHECK (!shown (83.6));
	CHECK (powcam.start == 135 && powcam.end >= POWCAM_NONE && !powcam.holder[0]);

	/* pent respawning first wins, and wins a tie */
	it (&pent, "pent", 6, 100, 0, 0, 120 - 300, 300);	/* respawns at 120 */
	quad.next = &pent;
	CHECK (!shown (110) && powcam.type == POWCAM_PENT && powcam.start == 115);
	cl.itemtimers = NULL;
	CHECK (!shown (111) && !powcam.timer);
	it (&pent, "pent", 6, 100, 0, 0, 140 - 300, 300);		/* respawns at 140, same as quad */
	cl.itemtimers = &quad;
	CHECK (!shown (130) && powcam.type == POWCAM_PENT && powcam.start == 135);
	quad.next = NULL;

	/* a match pause pushes the window back like the timers */
	CHECK (!shown (130));
	cl.paused = 1;
	CHECK (!shown (131));
	quad.start += 9; quad.end += 9;	/* what CL_UpdateItemTimers does meanwhile */
	CHECK (!shown (140) && powcam.start == 144);
	cl.paused = 0;
	quad.start += 9; quad.end += 9;
	CHECK (!shown (149) && powcam.start == 153);
	/* an open window moves with the pause too */
	CHECK (shown (153.5));
	cl.paused = 1;
	CHECK (shown (154));
	quad.start += 6; quad.end += 6;
	CHECK (shown (160) && powcam.start == 159 && powcam.start_transition == 159 + POWCAM_TRANSITION);
	cl.paused = 0;

	/* only observers and demos */
	cl.notobserver = 1;
	CHECK (!shown (161));
	cls.demoplayback = 1;
	CHECK (shown (161));
	cls.demoplayback = 0;
	cl.notobserver = 0;

	/* no cam during a match warmup, nor when off */
	strcpy (cl.serverinfo, "match");
	CHECK (!shown (162));
	cl.matchinp = 1;
	CHECK (shown (162));
	scr_powcam.value = 0;
	CHECK (!shown (162));
	scr_powcam.value = 1;

	/* hand-placed camera (hub dm3 quad); CRMod reports the floor under the item */
	cl.worldmodel = &world_b;
	strcpy (cl.mapname, "dm3");
	it (&quad, "quad", 9, 952, 296, 32, 200, 60);
	CHECK (shown (256));
	CHECK (powcam.camera.handplaced && powcam.camera.origin[0] == 986 && powcam.camera.angles[YAW] == 225);

	/* timers removed (new map): nothing to show */
	cl.itemtimers = NULL;
	CHECK (!shown (257) && !powcam.timer);
	/* other timers never schedule */
	it (&quad, "mega", 9, 0, 0, 0, 300, 20);
	cl.itemtimers = &quad;
	CHECK (!shown (330) && !powcam.timer);

	/* the slide-in eases from fully off to fully on */
	CHECK (SCR_PowcamEaseInExpo (0) == 0 && fabsf (SCR_PowcamEaseInExpo (1) - 1) < 1e-6f);

	/* A quad with no valid camera must not hide a later, valid pent. */
	strcpy (cl.mapname, "boxroom");
	cl.worldmodel = &world_a;
	SCR_PowcamReset ();
	it (&quad, "quad", 5, 500, 0, 0, 400, 60);
	it (&pent, "pent", 6, 0, 0, 0, 165, 300);
	quad.next = &pent; pent.next = NULL;
	cl.itemtimers = &quad;
	CHECK (shown (461) && powcam.type == POWCAM_PENT);

	/* A pickup on the opening tick with zero intro starts the outro. */
	SCR_PowcamReset ();
	scr_powcam_intro.value = 0;
	it (&quad, "quad", 5, 0, 0, 0, 500, 60);
	quad.next = NULL;
	CHECK (!shown (559));
	CHECK (shown (560));
	it (&quad, "quad", 5, 0, 0, 0, 560, 60);
	CHECK (shown (560) && powcam.end == 563.5);
	CHECK (!shown (563.6));
	scr_powcam_intro.value = 5;

	/* A relocated quad on a modified same-name map uses the automatic camera. */
	SCR_PowcamReset ();
	strcpy (cl.mapname, "dm3");
	it (&quad, "quad", 5, 0, 0, 0, 600, 60);
	CHECK (shown (656) && !powcam.camera.handplaced && !solid (powcam.camera.origin));

	/* Even a matching timer can't use a hand-placed camera inside a wall. */
	SCR_PowcamReset ();
	cl.worldmodel = &world_b;
	blocked_camera = 1;
	it (&quad, "quad", 5, 952, 296, 32, 700, 60);
	CHECK (shown (756) && !powcam.camera.handplaced && !solid (powcam.camera.origin));

	/* An unobstructed camera position still needs sight of the quad. */
	SCR_PowcamReset ();
	memset (powcam_autocams, 0, sizeof(powcam_autocams)); /* different map geometry */
	blocked_camera = 2;
	it (&quad, "quad", 5, 952, 296, 32, 800, 60);
	CHECK (shown (856) && !powcam.camera.handplaced && !solid (powcam.camera.origin));

	/* R_NewMap forgets the schedule and the automatic cameras of the old geometry. */
	{
		int i, cached = 0;
		CHECK (powcam.timer);
		for (i = 0; i < (int)countof(powcam_autocams); i++)
			cached |= powcam_autocams[i].world != NULL;
		CHECK (cached);
		SCR_PowcamNewMap ();
		for (i = 0; i < (int)countof(powcam_autocams); i++)
			CHECK (!powcam_autocams[i].world);
		CHECK (!powcam.timer && !powcam.world && powcam.start >= POWCAM_NONE);
	}
	CHECK (shown (857) && powcam.camera.ok);	/* rebuilt on the next frame */

	/* A live client that isn't an observer by its own userinfo never gets the cam,
	 * even before cl.notobserver has been worked out (it starts at 0). */
	CHECK (shown (858));
	strcpy (cl.scores[0].userinfo, "*observer=off");
	CHECK (!shown (858.1) && !powcam.timer);
	cl.scores[0].userinfo[0] = 0;
	CHECK (!shown (858.2));
	cl.realviewentity = 0;
	CHECK (!shown (858.3));
	cls.demoplayback = 1;	/* demos have no reliable observer keys */
	CHECK (shown (858.4));
	cls.demoplayback = 0;
	cl.realviewentity = 1;
	strcpy (cl.scores[0].userinfo, "observer=on");
	CHECK (shown (858.5));

	/* nan cvars (atof takes "nan") fall back to the defaults: the outro still ends */
	scr_powcam_intro.value = scr_powcam_outro.value = NAN;
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 900, 60);
	CHECK (!shown (954) && powcam.start == 955);
	CHECK (shown (956));
	it (&quad, "quad", 5, 952, 296, 32, 957, 60);
	CHECK (shown (957) && powcam.end == 960.5);
	CHECK (!shown (960.6));
	scr_powcam_size.value = NAN;
	CHECK (SCR_PowcamCvar (&scr_powcam_size, 0.1f, 0.5f, 0.25f) == 0.25f);
	scr_powcam_size.value = -3;
	CHECK (SCR_PowcamCvar (&scr_powcam_size, 0.1f, 0.5f, 0.25f) == 0.1f);
	scr_powcam_size.value = 1e30f;
	CHECK (SCR_PowcamCvar (&scr_powcam_size, 0.1f, 0.5f, 0.25f) == 0.5f);
	scr_powcam_intro.value = 1e30f;	/* huge: capped at 600 seconds */
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 1000, 1e6f);
	CHECK (!shown (1001) && powcam.start == 1000 + 1e6f - 600);
	scr_powcam.value = NAN;
	CHECK (!shown (1002));
	scr_powcam.value = 1;

	/* Pausing while intro >= duration (powcam.start == timer->start) must shift
	 * powcam.pickup too instead of treating the paused shift as a fresh pickup. */
	scr_powcam_intro.value = 60;
	scr_powcam_outro.value = 3.5f;
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 1100, 60);
	CHECK (shown (1100) && powcam.end >= POWCAM_NONE);
	cl.paused = 1;
	CHECK (shown (1101) && powcam.end >= POWCAM_NONE);
	quad.start += 5; quad.end += 5;
	CHECK (shown (1106) && powcam.end >= POWCAM_NONE && powcam.pickup == 1105);
	cl.paused = 0;

	/* Pausing right after a pickup keeps the holder-lookup window alive. */
	cl.scores[1].tinfo.time = 0;
	cl.scores[1].tinfo.items = 0;
	it (&quad, "quad", 5, 952, 296, 32, 1170, 60);
	CHECK (shown (1170.2) && powcam.end == 1173.5 && !powcam.holder[0]);
	cl.paused = 1;
	CHECK (shown (1170.5));
	quad.start += 4; quad.end += 4;
	CHECK (shown (1174.5) && !powcam.holder[0]);
	cl.paused = 0;
	cl.scores[1].tinfo.time = 2000;
	cl.scores[1].tinfo.items = IT_QUAD;
	cl.scores[1].tinfo.origin[0] = 952;
	cl.scores[1].tinfo.origin[1] = 296;
	cl.scores[1].tinfo.origin[2] = 60;
	CHECK (shown (1174.8) && !strcmp (powcam.holder, "griffin"));

	/* Time rewinding during an outro (demo seek) drops the future outro cleanly. */
	CHECK (shown (1175.0) && powcam.end < POWCAM_NONE && powcam.holder[0]);
	cls.demoplayback = 1;
	cls.demospeed = 1;
	it (&quad, "quad", 5, 952, 296, 32, 1100, 60);
	CHECK (shown (1158) && powcam.end >= POWCAM_NONE && !powcam.holder[0]);
	cls.demoplayback = 0;
	scr_powcam_intro.value = 5;

	/* CL_LerpPoint pulls cl.time back up to 1% of a snapshot past mtime[0], so a
	 * fast live client steps back a fraction of a millisecond. That is no rewind:
	 * the outro keeps its caption and a cam already up doesn't slide in again. */
	scr_powcam_intro.value = 5;
	scr_powcam_outro.value = 3.5f;
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 3000, 60);
	CHECK (shown (3056));
	it (&quad, "quad", 5, 952, 296, 32, 3062, 60);
	CHECK (shown (3063) && powcam.end == 3065.5);
	CHECK (shown (3062.9999) && powcam.end == 3065.5);
	CHECK (shown (3063.5) && powcam.end == 3065.5);
	CHECK (!shown (3065.6));
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 4000, 58);	/* respawned at 4058, still up */
	CHECK (shown (4060) && powcam.start == 4060);
	CHECK (shown (4070));
	CHECK (shown (4069.9999) && powcam.start == 4060 && powcam.end >= POWCAM_NONE);
	/* a long live frame hitch steps back further and is still no rewind */
	CHECK (shown (4071) && shown (4070.85) && powcam.start == 4060);

	/* In a demo a small step back is a rewind only while playing backwards. */
	cls.demoplayback = 1;
	cls.demospeed = 1;
	CHECK (shown (4072) && shown (4071.9999) && powcam.start == 4060);
	cls.demospeed = -1;
	CHECK (shown (4071.95) && powcam.start == 4071.95);	/* rescheduled from now */
	cls.demospeed = 1;
	CHECK (shown (4080) && powcam.start == 4071.95);
	cls.demoplayback = 0;

	/* A pause seen in one step by the cam and frame by frame by the timers can
	 * leave the two pickup times a rounding error apart. With the window opened
	 * on the pickup itself (intro as long as the respawn), that must not read as
	 * a new pickup. */
	scr_powcam_intro.value = 60;
	SCR_PowcamNewMap ();
	it (&quad, "quad", 5, 952, 296, 32, 5000, 60);
	CHECK (shown (5000) && powcam.start == 5000 && powcam.pickup == 5000);
	cl.paused = 1;
	CHECK (shown (5001));
	quad.start += 0.1; quad.end += 0.1;
	quad.start += 0.2; quad.end += 0.2;
	quad.start += 1e-9;	/* the rounding the separate steps can leave */
	cl.paused = 0;	/* unpaused by this frame: the cam shifts the paused 0.3 s once */
	CHECK (shown (5001.3) && powcam.end >= POWCAM_NONE);
	CHECK (shown (5030) && powcam.end >= POWCAM_NONE);
	it (&quad, "quad", 5, 952, 296, 32, 5031, 60);	/* a real pickup still counts */
	CHECK (shown (5031) && powcam.end == 5034.5);
	scr_powcam_intro.value = 5;

	printf ("PASS: powcam schedule, outro, holder, pent tie, pause, gate, cameras\n");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='qssm-powcam-') as temporary:
    work = Path(temporary)
    (work / 'test.c').write_text(source)
    compiler = shlex.split(os.environ.get('CC', 'cc'))
    binary = work / 'test'
    subprocess.run([*compiler, '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-function', '-O1', '-g',
                    '-fsanitize=address,undefined', 'test.c', '-o', str(binary), '-lm'],
                   cwd=work, check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True,
                            env={**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
    print(result.stdout + result.stderr, end='')
    raise SystemExit(result.returncode)
