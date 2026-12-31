"""Trace the real player-movement code against brushes at right angles.

Starting inside a rotated brush has to be reported like an unrotated one, and
a brush has to be ignored outside of its own rotated bounds, however solid its
hull is out there. A SOLID_BSP entity without a brush model is a box.

Run: python3 Misc/stress/test_pmove_rotated_brush.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
world = (ROOT / "Quake/world.c").read_text()
mathlib = (ROOT / "Quake/mathlib.c").read_text()
point_start = world.index("int SV_HullPointContents (hull_t *hull, int num, vec3_t p)\n{")
trace_start = world.index("enum\n{\n\trht_solid")
trace_end = world.index("/*\n==================\nSV_ClipMoveToEntity", trace_start)

source = r'''
#include "quakedef.h"
#include "pmove.h"
#include <assert.h>
#undef main

vec3_t vec3_origin;
cvar_t pr_checkextension = {"pr_checkextension", "1"};
static qcvm_t vm;
THREAD_LOCAL qcvm_t *qcvm = &vm;
playermove_t pmove;

void Sys_Error(const char *message, ...) { fputs(message, stderr); abort(); }
void Con_DPrintf(const char *message, ...) { (void)message; }
int SV_PointContents(vec3_t p) { (void)p; return CONTENTS_EMPTY; }
'''
source += world[point_start:world.index("\n}", point_start) + 2]
source += "\n" + world[trace_start:trace_end]
for declaration in ("void AngleVectors (", "void CrossProduct (", "void VectorScale ("):
    start = mathlib.index(declaration)
    source += mathlib[start:mathlib.index("\n}", start) + 2] + "\n"
start = world.index("static void\nWorld_AreaAddEntsToPmove (")
source += "int NUM_FOR_EDICT(edict_t *e) { (void)e; return 1; }\n"
source += world[start:world.index("\n}", start) + 2]
source += r'''
static qmodel_t *test_model;
static qmodel_t *get_model(int index) { (void)index; return test_model; }

/* An empty world and a solid 64 unit cube: six planes, solid inside. */
static mplane_t planes[6], air_plane = {{0, 0, 1}, -4096, 2};
static mclipnode_t cube_nodes[6], air_node = {0, {CONTENTS_EMPTY, CONTENTS_EMPTY}};
static qmodel_t air, cube;
/* A 256x32x32 water beam, and a cube whose player hull is solid everywhere. */
static mplane_t beam_planes[6];
static mclipnode_t beam_nodes[6];
static qmodel_t beam, leaky;

static void setup(void) {
    for (int i = 0; i < 6; i++) {
        int positive = !(i & 1);
        planes[i].type = i / 2;
        planes[i].normal[i / 2] = 1;
        planes[i].dist = positive ? 32 : -32;
        cube_nodes[i].planenum = i;
        cube_nodes[i].children[positive ? 0 : 1] = CONTENTS_EMPTY;
        cube_nodes[i].children[positive ? 1 : 0] = i == 5 ? CONTENTS_SOLID : i + 1;
    }
    for (int i = 0; i < 2; i++) {
        air.hulls[i].planes = &air_plane;
        air.hulls[i].clipnodes = &air_node;
        cube.hulls[i].planes = planes;
        cube.hulls[i].clipnodes = cube_nodes;
        cube.hulls[i].lastclipnode = 5;
    }
    air.type = cube.type = mod_brush;
    for (int i = 0; i < 3; i++) {
        air.mins[i] = -4096; air.maxs[i] = 4096;
        cube.mins[i] = -32; cube.maxs[i] = 32;
    }
    leaky = cube;
    leaky.hulls[1].firstclipnode = CONTENTS_SOLID;
    beam = cube;
    memcpy(beam_planes, planes, sizeof(planes));
    memcpy(beam_nodes, cube_nodes, sizeof(cube_nodes));
    beam_nodes[5].children[0] = CONTENTS_WATER;
    beam.mins[0] = -128; beam.maxs[0] = 128;
    beam.mins[1] = beam.mins[2] = -16; beam.maxs[1] = beam.maxs[2] = 16;
    for (int i = 0; i < 6; i++)
        beam_planes[i].dist = (i & 1) ? beam.mins[i / 2] : beam.maxs[i / 2];
    for (int i = 0; i < 2; i++) {
        beam.hulls[i].planes = beam_planes;
        beam.hulls[i].clipnodes = beam_nodes;
    }
}

/* yaw turns the beam's length, so these follow it around */
static void along(float yaw, float forward, float side, vec3_t out) {
    float s = sin(yaw * M_PI / 180), c = cos(yaw * M_PI / 180);
    VectorSet(out, 100 + c * forward - s * side, 200 + s * forward + c * side, 0);
}

int main(void) {
    static const vec3_t brush = {100, 200, 0};
    static const float yaws[] = {0, 90, 180, 270}, turns[] = {0, 30, 45, 90, 200};
    setup();
    for (int ext = 0; ext < 2; ext++)
    for (size_t i = 0; i < sizeof(yaws) / sizeof(yaws[0]); i++) {
        vec3_t inside = {100, 200, 0}, outside = {200, 200, 0}, beyond = {300, 200, 0};
        trace_t trace;

        pr_checkextension.value = ext;
        memset(&pmove, 0, sizeof(pmove));
        VectorSet(pmove.player_mins, -16, -16, -24);
        VectorSet(pmove.player_maxs, 16, 16, 32);
        pmove.skipent = -1;
        pmove.numphysent = 2;
        pmove.physents[0].model = &air;
        pmove.physents[1].model = &cube;
        pmove.physents[1].info = 1;
        VectorCopy(brush, pmove.physents[1].origin);
        pmove.physents[1].angles[YAW] = yaws[i];

        assert(!PM_TestPlayerPosition(inside) && "stuck in the brush");
        assert(PM_TestPlayerPosition(outside) && "clear of the brush");

        trace = PM_PlayerTrace(inside, inside, MASK_PLAYERSOLID);
        assert(trace.startsolid && trace.fraction == 0 && trace.entnum == 1);
        trace = PM_PlayerTrace(outside, beyond, MASK_PLAYERSOLID);
        assert(!trace.startsolid && trace.fraction == 1 && trace.endpos[0] == beyond[0]);
        trace = PM_PlayerTrace(outside, inside, MASK_PLAYERSOLID);
        assert(!trace.startsolid && trace.entnum == 1);
        assert(fabs(trace.endpos[0] - 132) < 0.1 && fabs(trace.endpos[1] - 200) < 0.1);
        assert(fabs(trace.plane.normal[0] - 1) < 0.001);

        /* Water and ladder volumes must not report contents the player isn't in. */
        pmove.physents[1].forcecontentsmask = CONTENTBIT_LADDER;
        assert(PM_ExtraBoxContents(inside) == CONTENTBIT_LADDER);
        assert(PM_ExtraBoxContents(outside) == 0);
    }

    for (int ext = 0; ext < 2; ext++)
    for (size_t i = 0; i < sizeof(turns) / sizeof(turns[0]); i++) {
        vec3_t inside = {100, 200, 0}, away = {600, 200, 0}, further = {600, 500, 0}, p;
        physent_t *pe = &pmove.physents[1];
        trace_t trace;

        pr_checkextension.value = ext;
        pe->angles[YAW] = turns[i];

        /* Solid space outside of the model's bounds isn't there. */
        pe->model = &leaky;
        pe->forcecontentsmask = 0;
        assert(!PM_TestPlayerPosition(inside));
        assert(PM_TestPlayerPosition(away) && "hull is solid outside of the bounds");
        trace = PM_PlayerTrace(away, further, MASK_PLAYERSOLID);
        assert(!trace.startsolid && trace.fraction == 1);
        pe->forcecontentsmask = CONTENTBIT_LADDER;
        assert(PM_ExtraBoxContents(inside) == CONTENTBIT_LADDER);
        assert(PM_ExtraBoxContents(away) == 0);

        /* Water has to turn with its brush. */
        pe->model = &beam;
        pe->forcecontentsmask = 0;
        along(turns[i], 120, 0, p);
        assert((PM_PointContents(p) & CONTENTBIT_WATER) && "end of the beam");
        along(turns[i], 0, 120, p);
        assert(!(PM_PointContents(p) & CONTENTBIT_WATER) && "beside the beam");
        pe->forcecontentsmask = CONTENTBIT_LAVA;
        along(turns[i], -120, 0, p);
        assert(PM_PointContents(p) & CONTENTBIT_LAVA);
        along(turns[i], 0, -120, p);
        assert(!(PM_PointContents(p) & CONTENTBIT_LAVA));
    }
    /* A 20 unit SOLID_BSP box with an alias model, next to a much larger box. */
    {
        static edict_t ents[2];
        static areanode_t node;
        static qmodel_t alias;
        vec3_t bounds[2] = {{-4096, -4096, -4096}, {4096, 4096, 4096}};
        vec3_t inside = {300, 0, 0}, near_box = {345, 0, 0}, start = {500, 0, 0};
        trace_t trace;

        PM_InitBoxHull();
        memset(&pmove, 0, sizeof(pmove));
        VectorSet(pmove.player_mins, -16, -16, -24);
        VectorSet(pmove.player_maxs, 16, 16, 32);
        pmove.skipent = -1;
        pmove.physents[0].model = &air;
        pmove.numphysent = 1;
        alias.type = mod_alias;
        test_model = &alias;
        vm.GetModel = get_model;
        vm.edicts = ents;
        node.axis = -1;
        node.solid_edicts.next = node.solid_edicts.prev = &node.solid_edicts;
        for (int i = 0; i < 2; i++) {
            float size = i ? 10 : 200;
            ents[i].v.solid = i ? SOLID_BSP : SOLID_BBOX;
            VectorSet(ents[i].v.origin, i ? 300 : -1000, 0, 0);
            VectorSet(ents[i].v.mins, -size, -size, -size);
            VectorSet(ents[i].v.maxs, size, size, size);
            VectorAdd(ents[i].v.origin, ents[i].v.mins, ents[i].v.absmin);
            VectorAdd(ents[i].v.origin, ents[i].v.maxs, ents[i].v.absmax);
            ents[i].area.next = &node.solid_edicts;
            ents[i].area.prev = node.solid_edicts.prev;
            node.solid_edicts.prev->next = &ents[i].area;
            node.solid_edicts.prev = &ents[i].area;
        }
        World_AreaAddEntsToPmove(NULL, &node, bounds);
        assert(pmove.numphysent == 3);
        assert(!PM_TestPlayerPosition(inside));
        assert(PM_TestPlayerPosition(near_box) && "used another entity's box");
        trace = PM_PlayerTrace(start, inside, MASK_PLAYERSOLID);
        assert(trace.entnum == 2 && fabs(trace.endpos[0] - 326) < 0.1);
    }
    puts("PASS: rotated and unrotated brushes give the same player traces");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-pmove-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    binary = work / "test"
    cc = shlex.split(os.environ.get("CC", "cc"))
    includes = [f"-I{ROOT / path}" for path in ("Quake", "Windows/SDL3/include")]
    subprocess.run([*cc, "-std=gnu11", "-O1", "-g", "-w", "-ftrivial-auto-var-init=pattern",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *includes,
                    str(work / "test.c"), str(ROOT / "Quake/pmovetst.c"), "-lm", "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
