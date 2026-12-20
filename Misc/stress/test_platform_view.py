#!/usr/bin/env python3
"""Ride fast platforms with the production relink and stair smoothing code.

Run: python3 Misc/stress/test_platform_view.py (requires cc and SDL3).
A lift rising faster than the 80 units per second stair filter used to pull the
view down by 12 units for the whole ride, as on Peril's gondola. The view must
follow the rendered deck and smooth only steps taken on it. Adapted from vkQuake
0271936. The entity loop is cut off after the platform check, before the effects
that need a renderer. No game data or window is needed.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
client = (ROOT / 'Quake/cl_main.c').read_text()
world = (ROOT / 'Quake/world.c').read_text()


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}\n', start) + 3]


relink = function(client, 'static double\t\tview_platform_z;')
cut = relink.index('// rotate binary objects locally')
relink = relink[:cut] + 'ent->forcelink = ent->snapped = false;\n\t}\n}\n'

point_contents = 'int SV_HullPointContents (hull_t *hull, int num, vec3_t p)\n{'
trace_start = world.index('enum\n{\n\trht_solid')
trace_end = world.index('/*\n==================\nSV_ClipMoveToEntity', trace_start)

source = r'''
#include "quakedef.h"
#include "pmove.h"
#include <assert.h>
#undef main

client_state_t cl;
client_static_t cls;
server_t sv;
playermove_t pmove;
static qcvm_t vm;
THREAD_LOCAL qcvm_t *qcvm = &vm;
int r_trace_line_cache_counter;
cvar_t pr_checkextension, cl_nolerp, cl_nopred, r_lerpmove, chase_active;
float host_netinterval = 1.0f / 72;
qboolean netdiag_active, noclip_anglehack;
static qboolean prediction_msg_shown;
entity_t **cl_visedicts;
int cl_numvisedicts, cl_maxvisedicts;
vec3_t vec3_origin;

void Sys_Error(const char *message, ...) { fputs(message, stderr); abort(); }
void Con_DPrintf(const char *message, ...) { (void)message; }
void Con_Printf(const char *message, ...) { (void)message; }
void NetDiag_Starved(void) {}
void SCR_UpdateZoom(void) {}
float anglemod(float a) { return a; }
void PScript_DelinkTrailstate(struct trailstate_s **tsk) { (void)tsk; }
static void CL_InterpolateViewAngles(float frac) { (void)frac; }
static void CL_ClientsidePowerupColor(entity_t *ent, int num) { (void)ent; (void)num; }
static void CL_DemoEyesMaybeAnimate(entity_t *ent, int num) { (void)ent; (void)num; }
qboolean CL_CTFPugSwapEntityModel(entity_t *ent) { (void)ent; return false; }
static int CL_EntityModelFlags(const entity_t *ent) { (void)ent; return 0; }
static qboolean CL_AttachEntity(entity_t *ent, float frac) { (void)ent; (void)frac; abort(); }
void PMCL_SetLegacyGlobals(const entity_t *ent, qboolean predicted) { (void)ent; (void)predicted; }

/* Predict a player who just stands there: it stays where the snapshot put it. */
void PMCL_SetMoveVars(void) {}
void PMCL_PlayerBounds(unsigned int solid, vec3_t mins, vec3_t maxs)
{
    (void)solid;
    VectorClear(mins);
    VectorClear(maxs);
}
void World_AddEntsToPmove(edict_t *ignore, vec3_t bounds[2]) { (void)ignore; (void)bounds; }
void PM_PlayerMove(float gamespeed) { (void)gamespeed; pmove.onground = true; }
'''
source += function(world, point_contents)
source += world[trace_start:trace_end]
for signature in ('float\tCL_LerpPoint (void)', 'static qboolean CL_LerpEntity(',
                  'static void CL_ResetTrail(', 'static qboolean CL_EntitySnappedOrStepJumped(',
                  'static qboolean CL_OnPlatform ('):
    source += function(client, signature)
source += relink
source += function(client, 'float CL_ViewCrouch (')
source += function(client, 'static void CL_CalcCrouch (void)')
source += r'''
#define NUM_ENTS 5
#define TICK (1.0 / 72)
#define STEP_TICK 36
#define FEET (24 + DIST_EPSILON)

static entity_t entities[NUM_ENTS + 1];
static qmodel_t deck, player;
/* the deck is 12 units higher from x = 0, so x = -16 for the player's hull */
static mplane_t planes[3] = {{{1, 0, 0}, -16, 0}, {{0, 0, 1}, 36, 2}, {{0, 0, 1}, 24, 2}};
static mclipnode_t nodes[3] = {{0, {1, 2}}, {1, {CONTENTS_EMPTY, CONTENTS_SOLID}},
                               {2, {CONTENTS_EMPTY, CONTENTS_SOLID}}};

static void snap(void)
{
    for (int i = 1; i <= NUM_ENTS; i++)
    {
        entities[i].forcelink = entities[i].snapped = true;
        VectorCopy(entities[i].msg_origins[0], entities[i].msg_origins[1]);
        VectorCopy(entities[i].msg_origins[0], entities[i].origin);
    }
}

/* Two snapshots' worth of state, as the parser would leave it. The first deck bounces
   around just below the rider. The next two meet under the rider at a seam. */
static void snapshot(int tick, float speed, const int *decks, int rider)
{
    cl.mtime[1] = cl.mtime[0];
    cl.mtime[0] += TICK;
    for (int i = 1; i <= NUM_ENTS; i++)
    {
        entity_t *ent = &entities[i];
        ent->msgtime = cl.mtime[0];
        VectorCopy(ent->msg_origins[0], ent->msg_origins[1]);
        ent->msg_origins[0][0] = tick * TICK * 169.660263;
        ent->msg_origins[0][1] = 0;
        ent->msg_origins[0][2] = tick * TICK * speed;
    }
    entities[decks[0]].msg_origins[0][2] -= 4 + (tick & 1) * 3;
    entities[decks[1]].msg_origins[0][1] = -128;
    entities[decks[2]].msg_origins[0][1] = 128;
    entities[rider].msg_origins[0][0] += tick < STEP_TICK ? -17 : -15;
    entities[rider].msg_origins[0][2] += FEET + (tick < STEP_TICK ? 0 : 12);
}

static void ride(float speed, int rider, int snaptick, qboolean predict, int frames)
{
    int decks[4], num = 0;

    memset(entities, 0, sizeof(entities));
    for (int i = 1; i <= NUM_ENTS; i++)
    {
        entities[i].model = i == rider ? &player : &deck;
        if (i != rider)
            decks[num++] = i;
    }
    entities[decks[3]].model = &player;    /* a bystander */
    cl.entities = entities;
    cl.num_entities = NUM_ENTS + 1;
    cl.viewentity = rider;
    cl.onground = true;
    cl.stats[STAT_HEALTH] = 100;
    cl.time = cl.mtime[0] = 1;
    cls.signon = SIGNONS;
    cl.ackedmovemessages = cl.movemessages = predict;
    entities[rider].netstate.pmovetype = predict ? MOVETYPE_WALK : 0;

    for (int tick = 0; tick < 72; tick++)
    {
        snapshot(tick, speed, decks, rider);
        if (!tick || tick == snaptick)
            snap();
        for (int frame = 1; frame <= frames; frame++)
        {
            cl.oldtime = cl.time;
            cl.time = cl.mtime[1] + TICK * frame / frames;
            CL_RelinkEntities();
            CL_CalcCrouch();
            const float *origin = entities[rider].origin;
            float scripted = CL_ViewCrouch(origin, cl.onground, true);
            assert(cl.onground && cl.crouch <= 0);
            assert(fabs(scripted - cl.crouch) < 0.001 && "CSQC smooths the same ride");

            if (predict)
            {
                /* The rendered deck takes a tick to catch up with the player. */
                float lag = speed > 0 ? speed * TICK + 0.01f : 0;
                if (tick < STEP_TICK)
                    assert(cl.crouch >= -lag && "prediction must not bring the dip back");
                else
                    assert(cl.crouch >= -12.001);
                continue;
            }
            /* The stair filter climbs the step at 80 units per second. */
            double step = (tick - STEP_TICK + (double)frame / frames) * TICK * 80;
            step = tick < STEP_TICK ? 0 : tick >= snaptick && snaptick > STEP_TICK ? 12 : q_min(step, 12);
            double view = origin[2] + cl.crouch;
            double want = entities[decks[1]].origin[2] + FEET + step;
            double above = 0.002;
            /* Going down, a step starts from where the deck was a frame ago. */
            if (speed < 0 && step > 0 && step < 12)
                above -= speed * TICK / frames;
            assert(view - want > -0.002 && "the view must not dip into the deck");
            assert(view - want < above);
        }
    }
    assert(fabsf(cl.crouch) < (predict ? fabsf(speed) * TICK + 0.01f : 0.002f));
}

int main(void)
{
    static const float speeds[] = {0, 40, 105.902771f, 300, -105.902771f, -300};

    qcvm->worldmodel = &player;
    player.type = mod_alias;
    deck.type = mod_brush;
    deck.hulls[1] = (hull_t){.clipnodes = nodes, .planes = planes, .lastclipnode = 2,
                             .clip_mins = {-16, -16, -24}, .clip_maxs = {16, 16, 32}};
    VectorSet(deck.mins, -128, -128, -64);
    VectorSet(deck.maxs, 128, 128, 12);

    for (int extended = 0; extended < 2; extended++)
    for (int demo = 0; demo < 2; demo++)
    for (size_t s = 0; s < countof(speeds); s++)
    /* the rider may be relinked before, between or after the platforms */
    for (int rider = 1; rider <= NUM_ENTS; rider++)
    for (int frames = 1; frames <= 4; frames++)
    {
        pr_checkextension.value = extended;
        cls.demoplayback = demo;
        ride(speeds[s], rider, -1, false, frames);
        ride(speeds[s], rider, 18, false, frames);    /* starting a recording resets the deltas */
        ride(speeds[s], rider, 38, false, frames);    /* and ends a step in progress */
        ride(speeds[s], rider, -1, true, frames);
    }
    puts("PASS: the view follows fast platforms up and down and smooths only steps taken on them");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-platform-view-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-O1', '-g', '-ffp-contract=off', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', str(ROOT / 'Quake'), *sdl_flags,
                    'test.c', '-o', 'test', '-lm'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
