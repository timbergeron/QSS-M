#!/usr/bin/env python3
"""Drop items through layered solid with the production world.c collision code.

Run: python3 Misc/stress/test_droptofloor.py (requires cc and SDL3).
All of world.c is real; only the VM, console and cvars around it are stubbed.
No game data or window is needed. vkQuake #787: an item spawned inside solid
fell through the neighbouring solid leaf and into the room below.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]

source = r'''
#include "world.c"
#include <assert.h>
#undef main

client_state_t cl;
server_t sv;
server_static_t svs;
playermove_t pmove;
static qcvm_t vm;
THREAD_LOCAL qcvm_t *qcvm = &vm;
THREAD_LOCAL globalvars_t *pr_global_struct;
cvar_t pr_checkextension, sv_antilag;
int mod_generation;
vec3_t vec3_origin;

static edict_t edicts[2];
static qmodel_t worldmodel;
static mclipnode_t nodes[8];
static mplane_t planes[8];

void Sys_Error(const char *message, ...) { fputs(message, stderr); abort(); }
void Con_Warning(const char *message, ...) { fputs(message, stderr); abort(); }
void Con_DPrintf(const char *message, ...) { (void)message; }
const char *PR_GetString(int num) { (void)num; return ""; }
void PR_ExecuteProgram(func_t fnum) { (void)fnum; abort(); }
eval_t *GetEdictFieldValue(edict_t *ed, int offset) { (void)ed; (void)offset; return NULL; }
edict_t *EDICT_NUM(int n) { return &edicts[n]; }
int NUM_FOR_EDICT(edict_t *ent) { return (int)(ent - edicts); }
float SV_AntilagFrac(void) { return 0; }
float SV_AntilagMaxRewind(void) { return 0; }
float anglemod(float a) { return a; }
void AngleVectors(vec3_t a, vec3_t f, vec3_t r, vec3_t u) { (void)a; (void)f; (void)r; (void)u; abort(); }
void CrossProduct(const vec3_t a, const vec3_t b, vec3_t c) { (void)a; (void)b; (void)c; abort(); }
void VectorInverse(vec3_t v) { (void)v; abort(); }
int BoxOnPlaneSide(vec3_t mins, vec3_t maxs, mplane_t *p) { (void)mins; (void)maxs; (void)p; abort(); }
void ClearLink(link_t *l) { l->prev = l->next = l; }
void RemoveLink(link_t *l) { l->next->prev = l->prev; l->prev->next = l->next; }
void InsertLinkBefore(link_t *l, link_t *before)
{
    l->next = before;
    l->prev = before->prev;
    l->prev->next = l;
    l->next->prev = l;
}

static qmodel_t *get_model(int index) { return index == 1 ? &worldmodel : NULL; }

/* Floor planes from the top down; contents above each one, then below the last. */
static void world(int count, const float *heights, const int *contents)
{
    memset(&vm, 0, sizeof(vm));
    memset(edicts, 0, sizeof(edicts));
    memset(&worldmodel, 0, sizeof(worldmodel));
    for (int i = 0; i < count; i++)
    {
        planes[i] = (mplane_t){{0, 0, 1}, heights[i], 2};
        nodes[i].planenum = i;
        nodes[i].children[0] = contents[i];
        nodes[i].children[1] = i + 1 < count ? i + 1 : contents[count];
    }
    worldmodel.type = mod_brush;
    for (int i = 0; i < 3; i++)
    {
        hull_t *hull = &worldmodel.hulls[i];
        hull->clipnodes = nodes;
        hull->planes = planes;
        hull->lastclipnode = count - 1;
        worldmodel.mins[i] = -1024;
        worldmodel.maxs[i] = 1024;
    }
    /* as Mod_LoadClipnodes sets up the player sized hull */
    hull_t *hull = &worldmodel.hulls[1];
    hull->clip_mins[0] = hull->clip_mins[1] = -16;
    hull->clip_mins[2] = -24;
    hull->clip_maxs[0] = hull->clip_maxs[1] = 16;
    hull->clip_maxs[2] = 32;

    vm.edicts = edicts;
    vm.edict_size = sizeof(edicts[0]);
    vm.num_edicts = 2;
    vm.worldmodel = &worldmodel;
    vm.GetModel = get_model;
    edicts[0].v.solid = SOLID_BSP;
    edicts[0].v.movetype = MOVETYPE_PUSH;
    edicts[0].v.modelindex = 1;
    SV_ClearWorld();
}

static edict_t *item(float z)
{
    edict_t *ent = &edicts[1];
    SV_UnlinkEdict(ent);
    memset(ent, 0, sizeof(*ent));
    for (int i = 0; i < 2; i++)
    {
        ent->v.mins[i] = -16;
        ent->v.maxs[i] = 16;
    }
    ent->v.maxs[2] = 56;
    ent->v.origin[2] = z;
    VectorSubtract(ent->v.maxs, ent->v.mins, ent->v.size);
    ent->v.solid = SOLID_TRIGGER;
    ent->v.groundentity = -1;
    return ent;
}

/* The player hull's origin is 24 above its feet and the item's is at its feet. */
#define FEET(height) ((height) - 24)

static void lands(float start, float floor, edict_t *ground)
{
    edict_t *ent = item(start);
    assert(SV_DropToFloor(ent));
    assert(fabs(ent->v.origin[2] - (floor + DIST_EPSILON)) < 0.001f);
    assert((int)ent->v.flags & FL_ONGROUND);
    assert(ent->v.groundentity == EDICT_TO_PROG(ground));
    assert(fabs(ent->v.absmin[2] - (ent->v.origin[2] - 1)) < 0.001f && "must be relinked");
}

static void stays(float start)
{
    edict_t *ent = item(start);
    assert(!SV_DropToFloor(ent));
    assert(ent->v.origin[2] == start);
    assert(!((int)ent->v.flags & FL_ONGROUND));
    assert(ent->v.groundentity == -1);
}

int main(void)
{
    /* vanilla's hull check and the extended one must place items alike */
    for (int extended = 0; extended < 2; extended++)
    {
        pr_checkextension.value = extended;

        /* a plain room, and a floor too far down */
        world(1, (float[]){0}, (int[]){CONTENTS_EMPTY, CONTENTS_SOLID});
        lands(FEET(100), FEET(0), &edicts[0]);
        stays(FEET(300));

        /* buried for good */
        world(1, (float[]){200}, (int[]){CONTENTS_EMPTY, CONTENTS_SOLID});
        stays(FEET(100));

        /* original maps rely on dropping out of a single solid leaf */
        world(2, (float[]){40, -50}, (int[]){CONTENTS_SOLID, CONTENTS_EMPTY, CONTENTS_SOLID});
        lands(FEET(60), FEET(-50), &edicts[0]);

        /* but a second solid leaf below it is a floor, with another room under it */
        world(3, (float[]){40, 20, -50},
              (int[]){CONTENTS_SOLID, CONTENTS_SOLID, CONTENTS_EMPTY, CONTENTS_SOLID});
        stays(FEET(60));
    }
    puts("PASS: droptofloor lands items, leaves single solid leaves and won't cross into another room");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-droptofloor-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-O1', '-g', '-ffp-contract=off', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', str(ROOT / 'Quake'), *sdl_flags,
                    'test.c', '-o', 'test', '-lm'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
