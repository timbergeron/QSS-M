"""Compile the production hull traces against small plane regression fixtures.

Run: python Misc/stress/test_bsp_hull_trace.py
On Windows, run from an MSVC developer command prompt.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
world = (ROOT / "Quake/world.c").read_text()
physics = (ROOT / "Quake/sv_phys.c").read_text()
mathlib = (ROOT / "Quake/mathlib.c").read_text()
particles = (ROOT / "Quake/r_part_fte.c").read_text()
point_start = world.index("int SV_HullPointContents (hull_t *hull, int num, vec3_t p)\n{")
trace_start = world.index("enum\n{\n\trht_solid")
trace_end = world.index("/*\n==================\nSV_ClipMoveToEntity", trace_start)
# particles and lightning walk the world with their own copy of the trace
client_start = particles.index("enum\n{\n\trht_solid")
client_end = particles.index("\nfloat CL_TraceLine (", client_start)
client_source = '#include "quakedef.h"\n'
for macro in ("#define FloatInterpolate(", "#define VectorInterpolate("):
    start = particles.index(macro)
    client_source += particles[start:particles.index("\n", start) + 1]
client_source += particles[client_start:client_end]

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

vec3_t vec3_origin;
cvar_t pr_checkextension = {"pr_checkextension", "1"};
static qcvm_t vm;
THREAD_LOCAL qcvm_t *qcvm = &vm;
static edict_t world;
static mplane_t plane = {{0.0f, 0.9950370192527771f, -0.0995040014386177f},
                         -874.836669921875f, 4};
static mclipnode_t node = {0, {CONTENTS_SOLID, CONTENTS_EMPTY}};
static hull_t hull;
void SV_Impact(edict_t *mover, edict_t *hit);
qboolean Q1BSP_RecursiveHullCheck(hull_t *hull, int num, float p1f, float p2f,
                                  vec3_t p1, vec3_t p2, trace_t *trace);

void Sys_Error(const char *message, ...) {
    fputs(message, stderr);
    abort();
}

void Con_DPrintf(const char *message, ...) {
    (void)message;
}
'''
source += world[point_start:world.index("\n}", point_start) + 2]
source += "\n" + world[trace_start:trace_end]
for text, declaration in (
    (mathlib, "int VectorCompare ("),
    (mathlib, "void CrossProduct ("),
    (mathlib, "void VectorScale ("),
    (physics, "#define\tSTOP_EPSILON"),
    (physics, "#define\tMAX_CLIP_PLANES"),
):
    start = text.index(declaration)
    source += text[start:text.index("\n}", start) + 2] + "\n"
source += r'''
void SV_Impact(edict_t *mover, edict_t *hit) {
    (void)mover;
    (void)hit;
}

trace_t SV_Move(vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end,
                int type, edict_t *mover) {
    (void)mins;
    (void)maxs;
    (void)type;
    (void)mover;
    trace_t trace = {0};
    trace.fraction = 1;
    trace.allsolid = true;
    VectorCopy(end, trace.endpos);
    SV_RecursiveHullCheck(&hull, start, end, &trace, CONTENTMASK_ANYSOLID);
    if (trace.fraction < 1 || trace.startsolid)
        trace.ent = &world;
    return trace;
}

int main(void) {
    hull.planes = &plane;
    hull.clipnodes = &node;
    world.v.solid = SOLID_BSP;
    vm.edicts = &world;
    pr_checkextension.value = 1;

    /* The leaning wall plane and short drop from UltraViolence. */
    vec3_t start = {574.081299f, -845.9000244f, 333.0f};
    vec3_t end = {574.081299f, -845.9000244f, 332.0f};
    assert(SV_HullPointContents(&hull, 0, start) == CONTENTS_EMPTY);
    assert(SV_HullPointContents(&hull, 0, end) == CONTENTS_SOLID);

    trace_t trace = SV_Move(start, vec3_origin, vec3_origin, end, MOVE_NORMAL, NULL);

    assert(trace.fraction < 1 && "trace must collide with the wall");
    assert(!trace.startsolid && !trace.allsolid);
    assert(trace.plane.normal[1] == -plane.normal[1]);
    assert(SV_HullPointContents(&hull, 0, trace.endpos) == CONTENTS_EMPTY);

    /* A rounded slide endpoint can re-hit that same plane at fraction zero. */
    edict_t player = {0};
    vec3_t contact = {574.081299f, -846.143921f, 330.561127f};
    VectorCopy(contact, player.v.origin);
    player.v.velocity[2] = -11.111111f;
    SV_FlyMove(&player, 1.0f / 72.0f, NULL);
    assert(player.v.origin[2] < contact[2] && "a repeated wall contact must not stop the slide");
    assert(SV_HullPointContents(&hull, 0, player.v.origin) == CONTENTS_EMPTY);

    /* Moving exactly along a 45 degree wall, after another plane split the sweep.
       The rounded split point falls behind the wall, so it must not divide by
       the zero distance the whole sweep covers towards the wall. */
    static const float slides[][5] = {
        /* x, y, distance along the wall, split dist, wall dist */
        {-271.75f, 857.0f, 3.125f, -269.006256f, 413.834229f},
        {728.5f, -1149.375f, 17.375f, 745.544861f, -297.603577f},
        {-247.875f, 1395.625f, 35.125f, -246.996872f, 811.581787f},
    };
    for (size_t i = 0; i < sizeof(slides) / sizeof(slides[0]); i++) {
        const float *slide = slides[i];
        mplane_t planes[2] = {{{1, 0, 0}, slide[3], 0},
                              {{0.70710677f, 0.70710677f, 0}, slide[4], 3}};
        mclipnode_t nodes[2] = {{0, {1, 1}}, {1, {CONTENTS_EMPTY, CONTENTS_SOLID}}};
        hull_t wall = {0};
        wall.planes = planes;
        wall.clipnodes = nodes;
        wall.lastclipnode = 1;
        vec3_t from = {slide[0], slide[1], 0};
        vec3_t to = {slide[0] + slide[2], slide[1] - slide[2], 0};
        assert(SV_HullPointContents(&wall, 0, from) == CONTENTS_EMPTY);
        assert(SV_HullPointContents(&wall, 0, to) == CONTENTS_EMPTY);
        for (int client = 0; client < 2; client++) {
            trace_t along = {0};
            along.fraction = 1;
            along.allsolid = true;
            if (client)
                Q1BSP_RecursiveHullCheck(&wall, 0, 0, 1, from, to, &along);
            else
                SV_RecursiveHullCheck(&wall, from, to, &along, CONTENTMASK_ANYSOLID);
            assert(along.fraction == 1 && "a sweep along a wall must not hit it");
            assert(!along.startsolid && !along.allsolid);
        }
    }
    puts("PASS: hull traces block entry, slide down a leaning wall and run along a parallel one");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-bsp-hull-trace-") as directory:
    work = Path(directory)
    (work / "test.c").write_text(source)
    (work / "client.c").write_text(client_source)
    includes = [ROOT / "Quake", ROOT / "Windows/SDL3/include"]
    if os.name == "nt":
        exe = work / "test.exe"
        command = ["cl", "/nologo", "/O2", "/fp:precise",
                   *("/I" + str(path) for path in includes),
                   "test.c", "client.c", "/Fe:" + str(exe)]
    else:
        exe = work / "test"
        command = [*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-O2",
                   "-ffp-contract=off", *("-I" + str(path) for path in includes),
                   "test.c", "client.c", "-o", str(exe), "-lm"]
    subprocess.run(command, cwd=work, check=True)
    subprocess.run([str(exe)], cwd=work, check=True)
