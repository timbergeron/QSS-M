#!/usr/bin/env python3
"""Exercise the entity bounds of the server and client physics loops."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'
physics_source = (QUAKE / 'sv_phys.c').read_text()
start = physics_source.index('void SV_Physics (double frametime)')
end = physics_source.index('\n}', start) + 2

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

server_t sv;
server_static_t svs;
client_state_t cl;
client_static_t cls;
THREAD_LOCAL qcvm_t *qcvm;
THREAD_LOCAL globalvars_t *pr_global_struct;
cvar_t sv_freezenonclients, sv_gameplayfix_sameframeedicts;

static globalvars_t globals;
static edict_t edicts[5];
static int thinks[5], client_frames;

static void spawn(int slot)
{
    edicts[slot].free = false;
    edicts[slot].v.nextthink = qcvm->time + qcvm->frametime;
    if (slot >= qcvm->num_edicts)
        qcvm->num_edicts = slot + 1;
}

qboolean SV_RunThink(edict_t *ent)
{
    int slot = ent - edicts;

    if (ent->v.nextthink > 0)
    {
        ++thinks[slot];
        ent->v.nextthink = 0;
        if (slot >= 2 && slot < 4)
            spawn(slot + 1);
    }
    return true;
}

void PR_ExecuteProgram(func_t function)
{
    assert(function == globals.StartFrame && globals.self == 0);
    spawn(2);
}

void SV_Physics_Client(edict_t *ent, int num)
{
    assert(num == 1 && ent == &edicts[1]);
    ++client_frames;
}

static void SV_PushScratch_Reset(void) {}
static void SV_MoveChain(edict_t *ent, int link, const vec3_t origin, const vec3_t angles) { abort(); }
void SV_LinkEdict(edict_t *ent, qboolean touch_triggers) { abort(); }
eval_t *GetEdictFieldValue(edict_t *ent, int field) { abort(); }
void SV_Physics_Pusher(edict_t *ent) { abort(); }
void SV_Physics_Noclip(edict_t *ent) { abort(); }
void SV_Physics_Step(edict_t *ent) { abort(); }
void SV_Physics_Toss(edict_t *ent) { abort(); }
static void SV_Physics_Follow(edict_t *ent) { abort(); }
qboolean SV_CheckWater(edict_t *ent) { abort(); }
void SV_AddGravity(edict_t *ent) { abort(); }
void SV_CheckStuck(edict_t *ent) { abort(); }
void SV_WalkMove(edict_t *ent) { abort(); }
void Host_EndGame(const char *format, ...) { abort(); }
'''
source += physics_source[start:end]
source += r'''

static void reset(qcvm_t *vm)
{
    qcvm = vm;
    memset(vm, 0, sizeof(*vm));
    memset(&globals, 0, sizeof(globals));
    memset(edicts, 0, sizeof(edicts));
    memset(thinks, 0, sizeof(thinks));
    client_frames = 0;
    svs.maxclients = 1;
    sv_freezenonclients.value = sv_gameplayfix_sameframeedicts.value = 0;
    pr_global_struct = &globals;
    vm->globals = (float *)&globals;
    vm->edicts = edicts;
    vm->edict_size = sizeof(edicts[0]);
    vm->num_edicts = 3;
    vm->extfields.movechain = vm->extfields.customphysics = -1;
    vm->time = 1;
    edicts[2].v.nextthink = 1;
}

int main(void)
{
    float full_physics = 2;

    reset(&sv.qcvm);
    SV_Physics(.125);
    assert(qcvm->num_edicts == 4 && thinks[2] == 1 && thinks[3] == 0);
    SV_Physics(.125);
    assert(qcvm->num_edicts == 5 && thinks[3] == 1 && thinks[4] == 0);
    SV_Physics(.125);
    assert(thinks[4] == 1);

    reset(&sv.qcvm);
    sv_gameplayfix_sameframeedicts.value = 1;
    SV_Physics(.125);
    assert(qcvm->num_edicts == 5 && thinks[2] == 1 && thinks[3] == 1 && thinks[4] == 1);

    reset(&sv.qcvm);
    qcvm->num_edicts = 4;
    edicts[3].free = true;
    SV_Physics(.125);
    assert(thinks[3] == 1 && thinks[4] == 0);

    reset(&sv.qcvm);
    qcvm->num_edicts = 2;
    globals.StartFrame = 1;
    SV_Physics(.125);
    assert(thinks[2] == 1 && thinks[3] == 0);

    reset(&sv.qcvm);
    sv_gameplayfix_sameframeedicts.value = sv_freezenonclients.value = 1;
    edicts[0].v.nextthink = 1;
    SV_Physics(.125);
    assert(thinks[0] == 1 && client_frames == 1 && thinks[2] == 0 && qcvm->time == 1);

    reset(&cl.qcvm);
    qcvm->extglobals.physics_mode = &full_physics;
    sv_gameplayfix_sameframeedicts.value = sv_freezenonclients.value = 1;
    SV_Physics(.125);
    assert(qcvm->num_edicts == 4 && thinks[2] == 1 && thinks[3] == 0 && qcvm->time == 1.125);

    puts("PASS: default and same-frame edicts, reused slots, StartFrame, freeze, and CSQC");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-same-frame-edicts-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-o', 'test'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
