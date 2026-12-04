#!/usr/bin/env python3
"""Exercise vanilla area-node depth, platform-riding lerp targets and trail resets."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'


def function(name, signature):
    text = (QUAKE / name).read_text()
    start = text.index(signature)
    end = text.index('\n}\n', start) + 3
    return text[start:end]


relink = function('cl_main.c', 'void CL_RelinkEntities (void)')
# a jump is a non-movestep forcelink or an unpredicted teleport, judged this frame
assert 'jumped = CL_EntitySnappedOrStepJumped (ent);' in relink
assert re.search(r'if \(!predicted\)\s*jumped = true;', relink)
# scripted trails restart at the jump, classic trails restart after the bob offset
oldorg_at = relink.index('if (jumped)\n\t\t{\n\t\t\tVectorCopy (ent->origin, oldorg);\n\t\t\tPScript_DelinkTrailstate(&ent->trailstate);\n\t\t}')
bob_at = relink.index('ent->origin[2] += sin(bobjrotate')
reset_at = relink.index('if (jumped)\n\t\t\tCL_ResetTrail(ent);')
assert oldorg_at < bob_at < reset_at < relink.index('PScript_ParticleTrail(oldorg')
# the dead hidden viewentity resets too, and entities without a classic trail stay current
dead = relink.index('if (hidden_viewentity && cl.stats[STAT_HEALTH] <= 0)')
assert dead < relink.index('CL_ResetTrail(ent);', dead) < oldorg_at
assert relink.count('classic_trail = CL_RocketTrail(ent, ') == 7
assert re.search(r'if \(!classic_trail\)\s*CL_ResetTrail\(ent\);\s*ent->forcelink = ent->snapped = false;', relink)
assert relink.count('ent->forcelink = ent->snapped = false;') == 2
# only real snaps set snapped: both parsers' forcelink blocks and a demo rewind
assert (QUAKE / 'cl_parse.c').read_text().count('ent->forcelink = true;\n\t\tent->snapped = true;') == 1
assert (QUAKE / 'cl_parse.c').read_text().count('ent->forcelink = true;\n\t\t\tent->snapped = true;') == 1
assert 'ent->snapped = true;\t// a rewind relocates everything' in function('cl_demo.c', 'static void CL_DemoRewindApplyEntity(')
# a blocked pusher voids the ride prediction of everything it moved back
physics = (QUAKE / 'sv_phys.c').read_text()
assert physics.count('lastthink = 0;\t// sv_smoothplatformlerps: the ride didn\'t happen') == 2

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

server_t sv;
server_static_t svs;
client_state_t cl;
client_static_t cls;
qboolean isDedicated;
THREAD_LOCAL qcvm_t *qcvm;
THREAD_LOCAL globalvars_t *pr_global_struct;
cvar_t pr_checkextension, sv_fte_createareanode, sv_smoothplatformlerps, r_lerpmove, sv_gravity, sv_sound_land;

static qboolean local_client, airborne;
static int thinks;
qboolean SV_IsLocalClient(const client_t *client) { return local_client; }
void SV_AddGravity(edict_t *ent) {}
void SV_CheckVelocity(edict_t *ent) {}
int SV_FlyMove(edict_t *ent, float time, trace_t *steptrace)
{
    if (!airborne)
        ent->v.flags = (int)ent->v.flags | FL_ONGROUND;
    return 0;
}
void SV_LinkEdict(edict_t *ent, qboolean touch_triggers) {}
static void World_StartSound(edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation) {}
qboolean SV_RunThink(edict_t *ent) { ++thinks; return true; }
void SV_CheckWaterTransition(edict_t *ent) {}

void ClearLink(link_t *l) { l->prev = l->next = l; }

static vec3_t trail_start, trail_end;
static int trails;
void R_RocketTrail(vec3_t start, vec3_t end, int type)
{
    VectorCopy(start, trail_start);
    VectorCopy(end, trail_end);
    ++trails;
}
'''
source += function('pr_edict.c', 'edict_t *ED_LiveEdictFromOffset(')
source += function('mathlib.c', 'int VectorCompare (')
source += function('world.c', 'areanode_t *SV_CreateAreaNode (')
source += function('sv_phys.c', 'void SV_Physics_Step (')
source += function('sv_phys.c', 'static void SV_PredictPlatformThinkPos (')
source += function('sv_main.c', 'static const float *SV_NetOrigin (')
source += function('cl_main.c', 'static void CL_ResetTrail(')
source += function('cl_main.c', 'static qboolean CL_EntitySnappedOrStepJumped(')
source += function('cl_main.c', 'static qboolean CL_RocketTrail(')
source += r'''

static int area_nodes(float checkextension, float fte)
{
    vec3_t mins = {-4096, -4096, -4096}, maxs = {4096, 4096, 4096};

    pr_checkextension.value = checkextension;
    sv_fte_createareanode.value = fte;
    qcvm->numareanodes = 0;
    SV_CreateAreaNode(0, mins, maxs);
    return qcvm->numareanodes;
}

static edict_t edicts[4];
static client_t client;

static void platform(void)
{
    qcvm = &sv.qcvm;
    memset(qcvm, 0, sizeof(*qcvm));
    memset(edicts, 0, sizeof(edicts));
    qcvm->edicts = edicts;
    qcvm->edict_size = sizeof(edicts[0]);
    qcvm->num_edicts = 4;
    qcvm->time = 10;
    qcvm->frametime = 1.0 / 72;
    sv_smoothplatformlerps.value = r_lerpmove.value = 1;
    isDedicated = local_client = airborne = false;
    sv_sound_land.string = "";

    edicts[1].v.movetype = MOVETYPE_PUSH;
    edicts[1].v.velocity[2] = 100;
    edicts[1].v.ltime = 5;
    edicts[1].v.nextthink = 7;

    edicts[2].v.movetype = MOVETYPE_STEP;
    edicts[2].v.flags = FL_ONGROUND;
    edicts[2].v.groundentity = EDICT_TO_PROG(&edicts[1]);
    edicts[2].v.origin[2] = 64;
    edicts[2].v.nextthink = 10.1;
}

int main(void)
{
    const float *origin;
    entity_t ent;

    qcvm = &sv.qcvm;
    assert(area_nodes(1, 0) == 31);
    assert(area_nodes(0, 0) == 31);
    assert(area_nodes(1, 1) > 31 && area_nodes(1, 1) <= AREA_NODES);
    assert(area_nodes(0, 1) == area_nodes(1, 1));

#define PREDICT() SV_PredictPlatformThinkPos(&edicts[2], 10)
#define SENT() SV_NetOrigin(&client, &edicts[2])
#define PREDICTED (SENT() == edicts[2].predthinkpos)

    // the pusher carries the monster for 7 whole server frames before its next think
    platform();
    PREDICT();
    assert(edicts[2].lastthink == 10);
    assert(fabsf(edicts[2].predthinkpos[2] - (64 + 100 * 7.0f / 72)) < 0.001f);
    assert(PREDICTED);
    qcvm->time = 10.2;
    assert(!PREDICTED);
    qcvm->time = 10.104;
    assert(PREDICTED);
    qcvm->time = 10;
    sv_smoothplatformlerps.value = 0;
    assert(!PREDICTED);
    sv_smoothplatformlerps.value = 1;

    // a pusher that runs after the monster clears FL_ONGROUND before the send
    edicts[2].v.flags = 0;
    assert(PREDICTED);
    // ...but the monster's own freefall that doesn't land drops the prediction
    airborne = true;
    SV_Physics_Step(&edicts[2]);
    assert(thinks == 1 && !edicts[2].lastthink && !PREDICTED);
    platform();
    PREDICT();
    edicts[2].v.flags = 0;
    SV_Physics_Step(&edicts[2]);
    assert(edicts[2].lastthink && PREDICTED);

    // a lift that stops or reverses, or a monster that steps off, voids the prediction
    platform();
    PREDICT();
    edicts[1].v.velocity[2] = -100;
    assert(!PREDICTED);
    edicts[1].v.velocity[2] = 0;
    assert(!PREDICTED);
    platform();
    PREDICT();
    edicts[2].v.groundentity = 0;
    assert(!PREDICTED);
    platform();
    PREDICT();
    edicts[1].free = true;
    assert(!PREDICTED);

    // the lift carries rider and pusher together; anything else moving the rider voids it
    platform();
    PREDICT();
    edicts[1].v.origin[2] += 5;
    edicts[2].v.origin[2] += 5;
    assert(PREDICTED);
    edicts[2].v.origin[2] += 0.5f;	// an elevator nudge stays within tolerance
    assert(PREDICTED);
    edicts[2].v.origin[0] = 512;	// setorigin by QuakeC
    assert(!PREDICTED);
    // the pusher starting to rotate, or turning into something else, voids it too
    platform();
    PREDICT();
    edicts[1].v.avelocity[1] = 90;
    assert(!PREDICTED);
    platform();
    PREDICT();
    edicts[1].v.movetype = MOVETYPE_NONE;
    assert(!PREDICTED);

    // only the local client's r_lerpmove is known
    platform();
    PREDICT();
    r_lerpmove.value = 0;
    assert(PREDICTED);
    local_client = true;
    assert(!PREDICTED);
    isDedicated = true;
    assert(PREDICTED);

    // csqc never predicts or substitutes
    platform();
    qcvm = &cl.qcvm;
    memcpy(qcvm, &sv.qcvm, sizeof(*qcvm));
    PREDICT();
    assert(!edicts[2].lastthink);
    qcvm = &sv.qcvm;
    PREDICT();
    qcvm = &cl.qcvm;
    assert(!PREDICTED);
    qcvm = &sv.qcvm;

    // the prediction stops where the pusher's move ends
    platform();
    edicts[1].v.nextthink = 5.03;
    PREDICT();
    assert(fabsf(edicts[2].predthinkpos[2] - (64 + 100 * 0.03f)) < 0.001f);

    // nothing to predict: stopped, rotating or non-pusher ground, airborne or non-step riders
    platform();
    edicts[1].v.velocity[2] = 0;
    PREDICT();
    assert(!edicts[2].lastthink && !PREDICTED);
    platform();
    edicts[1].v.avelocity[1] = 90;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[1].v.movetype = MOVETYPE_WALK;	// standing on a running player
    edicts[1].v.velocity[0] = 320;
    edicts[1].v.nextthink = qcvm->time;
    edicts[1].v.ltime = 0;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.flags = 0;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.movetype = MOVETYPE_TOSS;
    PREDICT();
    assert(!edicts[2].lastthink);

    // bad think times: far away, already past, or under one frame away
    platform();
    edicts[2].v.nextthink = 11;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.nextthink = 0.1;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.nextthink = 10.01;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    qcvm->frametime = 1e-30;
    PREDICT();
    assert(edicts[2].lastthink && fabsf(edicts[2].predthinkpos[2] - (64 + 100 * 0.1f)) < 0.01f);

    // bad ground entities: freed, past the end, negative, unaligned, itself
    platform();
    edicts[1].free = true;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.groundentity = 4 * qcvm->edict_size;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.groundentity = -qcvm->edict_size;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.groundentity = qcvm->edict_size + 4;
    PREDICT();
    assert(!edicts[2].lastthink);
    platform();
    edicts[2].v.groundentity = EDICT_TO_PROG(&edicts[2]);
    PREDICT();
    assert(!edicts[2].lastthink);

    // trails run from the last trail point and restart wherever the entity was reset
    memset(&ent, 0, sizeof(ent));
    cl.time = 1.0;
    cl.oldtime = 1.0 - 1.0 / 60;
    ent.trailorg[0] = 0; ent.trailorg[1] = ent.trailorg[2] = 0;
    ent.origin[0] = 10; ent.origin[1] = ent.origin[2] = 0;
    assert(CL_RocketTrail(&ent, 0));
    assert(trails == 1 && trail_start[0] == 0 && trail_end[0] == 10 && ent.trailorg[0] == 10);
    ent.origin[0] = 900; ent.origin[1] = ent.origin[2] = 0;
    CL_ResetTrail(&ent);
    assert(ent.trailorg[0] == 900 && ent.traildelay > 0);
    ent.origin[0] = 910; ent.origin[1] = ent.origin[2] = 0;
    CL_RocketTrail(&ent, 0);
    assert(trails == 2 && trail_start[0] == 900 && trail_end[0] == 910);
    cl.oldtime = 1.0 - 1.0 / 200;
    CL_RocketTrail(&ent, 0);
    assert(trails == 2);

    // step updates jump only past the lerp threshold; snapped entities always jump
    memset(&ent, 0, sizeof(ent));
    assert(!CL_EntitySnappedOrStepJumped(&ent));
    ent.forcelink = true;
    assert(!CL_EntitySnappedOrStepJumped(&ent));
    ent.lerpflags = LERP_MOVESTEP;
    ent.msg_origins[1][0] = 16;
    ent.msg_origins[0][0] = 24;
    assert(!CL_EntitySnappedOrStepJumped(&ent));
    ent.msg_origins[0][0] = 512;
    assert(CL_EntitySnappedOrStepJumped(&ent));
    ent.forcelink = false;
    assert(!CL_EntitySnappedOrStepJumped(&ent));
    ent.lerpflags = 0;
    ent.snapped = true;
    assert(CL_EntitySnappedOrStepJumped(&ent));

    puts("PASS: vanilla and fte area depth, platform lerp targets and their guards, trail resets");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-map-compat-ports-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-o', 'test', '-lm'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
