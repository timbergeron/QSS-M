"""Clip real CSQC moves against networked entities.

A clip hull can be solid outside of its model's bounds. The server never gets
that far, as it skips entities the move doesn't touch, so CSQC mustn't either.
Moves around rotated brushes are also run through the server's own linking and
clipping, as QC physics predicted in CSQC has to get the same results.

Run: python3 Misc/stress/test_csqc_network_clip.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
world = (ROOT / "Quake/world.c").read_text()
mathlib = (ROOT / "Quake/mathlib.c").read_text()


def function(text, declaration):
    start = text.index(declaration)
    return text[start:text.index("\n}", start) + 2] + "\n"


struct_end = world.index("} moveclip_t;")
box_start = world.index("static\thull_t\t\tbox_hull;")
trace_start = world.index("enum\n{\n\trht_solid")
trace_end = world.index("/*\n==================\nSV_ClipMoveToEntity", trace_start)

source = r'''
#include "quakedef.h"
#include "pmove.h"
#include <assert.h>
#undef main

cvar_t pr_checkextension = {"pr_checkextension", "1"};
static qcvm_t vm;
THREAD_LOCAL qcvm_t *qcvm = &vm;
client_state_t cl;
vec3_t vec3_origin;

void Sys_Error(const char *message, ...) { fputs(message, stderr); abort(); }
void Con_DPrintf(const char *message, ...) { (void)message; }
void Con_Warning(const char *message, ...) { (void)message; }
const char *PR_GetString(int num) { (void)num; return ""; }
int NUM_FOR_EDICT(edict_t *ent) { (void)ent; return 1; }
int mod_generation;
static int World_NetworkedEntityNumber(edict_t *ent) { (void)ent; return 0; }
#define SV_PushCache_RefreshEdict(ent)
#define SV_FindTouchedLeafs_WalkMargin(...)
#define SV_TouchLinks(ent)
void SV_UnlinkEdict(edict_t *ent) {
    ent->area.next->prev = ent->area.prev;
    ent->area.prev->next = ent->area.next;
    ent->area.prev = ent->area.next = NULL;
}
void InsertLinkBefore(link_t *link, link_t *before) {
    link->next = before;
    link->prev = before->prev;
    link->prev->next = link;
    before->prev = link;
}
'''
source += world[world.rindex("typedef struct", 0, struct_end):struct_end] + "} moveclip_t;\n"
source += "static unsigned int SV_EntityHitContents(const moveclip_t *clip, qboolean brush, qboolean corpse, float skin) { return clip->hitcontents; }\n"
source += "static qboolean SV_LaggedPlayerState(moveclip_t *clip, edict_t *ent, size_t num) { return false; }\n"
source += world[box_start:world.index("/*", world.index("return &box_hull;", box_start))]
source += function(world, "int SV_HullPointContents (hull_t *hull, int num, vec3_t p)\n{")
source += function(world, "static hull_t *SV_HullForEntityAtOrigin (")
source += world[trace_start:trace_end]
for declaration in ("static trace_t SV_ClipMoveToEntityAt (", "static void World_RotatedBounds (",
                    "void SV_LinkEdict (", "static void SV_ClipToLinks (",
                    "static void World_NetworkedBounds (", "static void World_ClipToNetwork (", "void SV_MoveBounds ("):
    source += function(world, declaration)
for declaration in ("void AngleVectors (", "void CrossProduct (", "void VectorInverse ("):
    source += function(mathlib, declaration)
source += r'''
static mplane_t planes[6];
static mclipnode_t nodes[6];
static entity_t entities[2];
static edict_t edicts[2];
static qmodel_t *get_model(int index) { (void)index; return entities[1].model; }

static trace_t clip_move(qboolean server, vec3_t start, vec3_t end, vec3_t mins, vec3_t maxs) {
    moveclip_t clip;
    memset(&clip, 0, sizeof(clip));
    clip.trace.fraction = 1;
    clip.start = start; clip.end = end;
    clip.mins = mins; clip.maxs = maxs;
    VectorCopy(mins, clip.mins2);
    VectorCopy(maxs, clip.maxs2);
    clip.hitcontents = CONTENTMASK_ANYSOLID;
    SV_MoveBounds(start, mins, maxs, end, clip.boxmins, clip.boxmaxs);
    if (server)
        SV_ClipToLinks(vm.areanodes, &clip);
    else
        World_ClipToNetwork(&clip);
    return clip.trace;
}

static trace_t move(vec3_t start, vec3_t end, vec3_t mins, vec3_t maxs) {
    return clip_move(false, start, end, mins, maxs);
}

/* Give the server the same brush, and expect the same trace from both. */
static trace_t same_move(vec3_t start, vec3_t end, vec3_t mins, vec3_t maxs) {
    edict_t *ent = &edicts[1];
    trace_t sv, cs;
    ent->v.solid = SOLID_BSP;
    ent->v.movetype = MOVETYPE_PUSH;
    VectorCopy(entities[1].origin, ent->v.origin);
    VectorCopy(entities[1].angles, ent->v.angles);
    VectorCopy(entities[1].model->mins, ent->v.mins);
    VectorCopy(entities[1].model->maxs, ent->v.maxs);
    VectorSubtract(ent->v.maxs, ent->v.mins, ent->v.size);
    SV_LinkEdict(ent, false);
    sv = clip_move(true, start, end, mins, maxs);
    cs = move(start, end, mins, maxs);
    assert(sv.fraction == cs.fraction && sv.startsolid == cs.startsolid && "differs from the server");
    return cs;
}

/* A box brush, with hull 1 expanded by the player's box as qbsp would. */
static void box_brush(qmodel_t *model, mplane_t *box, float x, float y, float z, vec3_t mins, vec3_t maxs) {
    VectorSet(model->maxs, x, y, z);
    VectorSet(model->mins, -x, -y, -z);
    model->type = mod_brush;
    for (int i = 0; i < 6; i++) {
        box[i].type = i / 2;
        box[i].normal[i / 2] = 1;
        box[i].dist = (i & 1) ? model->mins[i / 2] - maxs[i / 2] : model->maxs[i / 2] - mins[i / 2];
    }
    model->hulls[1].planes = box;
    model->hulls[1].clipnodes = nodes;
    model->hulls[1].lastclipnode = 5;
    VectorCopy(mins, model->hulls[1].clip_mins);
    VectorCopy(maxs, model->hulls[1].clip_maxs);
}

int main(void) {
    static const float yaws[] = {0, 45, 90};
    static qmodel_t cube, leaky, alias;
    vec3_t mins = {-16, -16, -24}, maxs = {16, 16, 32};
    vec3_t from = {-300, 0, 0}, to = {300, 0, 0}, far1 = {900, -100, 0}, far2 = {900, 100, 0};
    trace_t trace;

    pr_checkextension.value = 1;
    SV_InitBoxHull();
    for (int i = 0; i < 6; i++) {
        static const float dists[] = {48, -48, 48, -48, 56, -64};
        planes[i].type = i / 2;
        planes[i].normal[i / 2] = 1;
        planes[i].dist = dists[i];
        nodes[i].planenum = i;
        nodes[i].children[i & 1] = CONTENTS_EMPTY;
        nodes[i].children[!(i & 1)] = i == 5 ? CONTENTS_SOLID : i + 1;
    }
    cube.type = mod_brush;
    for (int i = 0; i < 3; i++) { cube.mins[i] = -32; cube.maxs[i] = 32; }
    cube.hulls[1].planes = planes;
    cube.hulls[1].clipnodes = nodes;
    cube.hulls[1].lastclipnode = 5;
    VectorCopy(mins, cube.hulls[1].clip_mins);
    VectorCopy(maxs, cube.hulls[1].clip_maxs);
    leaky = cube;
    leaky.hulls[1].firstclipnode = CONTENTS_SOLID;
    alias.type = mod_alias;

    vm.rotatingbmodelmode = ROTATINGBMODEL_EXTERNAL_ANGLES;
    cl.entities = entities;
    cl.num_entities = 2;

    for (size_t i = 0; i < sizeof(yaws) / sizeof(yaws[0]); i++) {
        entities[1].angles[YAW] = yaws[i];
        entities[1].netstate.solidsize = ES_SOLID_BSP;

        entities[1].model = &cube;
        trace = move(from, to, mins, maxs);
        assert(trace.fraction > 0.3 && trace.fraction < 0.5 && trace.entnum == 1);
        assert(move(far1, far2, mins, maxs).fraction == 1);

        entities[1].model = &leaky;
        trace = move(from, to, mins, maxs);
        assert(trace.startsolid && "reaches the model");
        trace = move(far1, far2, mins, maxs);
        assert(!trace.startsolid && trace.fraction == 1 && "solid outside of the bounds");

        /* A model without its hulls has nothing to clip against. */
        cube.needload = true;
        entities[1].model = &cube;
        assert(move(from, to, mins, maxs).fraction == 1);
        cube.needload = false;

        /* Players and monsters are boxes: 16 wide, 24 down, 32 up. */
        entities[1].model = &alias;
        entities[1].netstate.solidsize = 16 | (24 << 8) | ((32u + 32768) << 16);
        trace = move(from, to, mins, maxs);
        assert(fabs(trace.endpos[0] + 32) < 0.1 && trace.entnum == 1 && trace.hitbox);
        assert(move(far1, far2, mins, maxs).fraction == 1);
    }
    /* Rotated brushes are linked by a radius. That's looser than the brush beside
       a long beam, and tighter than the hull at the end of a pitched column, as
       the player's box was rotated along with it. pmove compares in the model's
       frame instead, but QC physics have to agree with the server's. */
    {
        static mplane_t beam_planes[6], column_planes[6];
        static qmodel_t beam, column;
        vec3_t beside = {90, -90, 0}, beside_end = {100, -100, 0};
        vec3_t across = {-90, -60, 0}, across_end = {-90, 60, 0};
        vec3_t along = {-300, 0, 0}, along_end = {300, 0, 0};

        vm.GetModel = get_model;
        vm.edicts = edicts;
        vm.areanodes[0].axis = -1;
        vm.areanodes[0].solid_edicts.next = vm.areanodes[0].solid_edicts.prev = &vm.areanodes[0].solid_edicts;
        entities[1].netstate.solidsize = ES_SOLID_BSP;

        box_brush(&beam, beam_planes, 128, 8, 8, mins, maxs);
        entities[1].model = &beam;
        VectorSet(entities[1].angles, 0, 45, 0);
        assert(same_move(along, along_end, mins, maxs).fraction < 1);
        assert(same_move(beside, beside_end, mins, maxs).fraction == 1);
        beam.hulls[1].firstclipnode = CONTENTS_SOLID;
        same_move(beside, beside_end, mins, maxs);

        box_brush(&column, column_planes, 8, 8, 64, mins, maxs);
        entities[1].model = &column;
        VectorSet(entities[1].angles, 90, 0, 0);
        assert(same_move(along, along_end, mins, maxs).fraction < 1);
        same_move(across, across_end, mins, maxs);
    }
    puts("PASS: CSQC moves only clip against networked entities they reach");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-netclip-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    binary = work / "test"
    cc = shlex.split(os.environ.get("CC", "cc"))
    includes = [f"-I{ROOT / path}" for path in ("Quake", "Windows/SDL3/include")]
    subprocess.run([*cc, "-std=gnu11", "-O1", "-g", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *includes,
                    str(work / "test.c"), "-lm", "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
