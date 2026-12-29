"""Trace the real player-movement code against brushes at right angles.

Starting inside a rotated brush has to be reported like an unrotated one.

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
source += r'''
/* An empty world and a solid 64 unit cube: six planes, solid inside. */
static mplane_t planes[6], air_plane = {{0, 0, 1}, -4096, 2};
static mclipnode_t cube_nodes[6], air_node = {0, {CONTENTS_EMPTY, CONTENTS_EMPTY}};
static qmodel_t air, cube;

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
}

int main(void) {
    static const vec3_t brush = {100, 200, 0};
    static const float yaws[] = {0, 90, 180, 270};
    setup();
    for (int ext = 0; ext < 2; ext++)
    for (size_t i = 0; i < sizeof(yaws) / sizeof(yaws[0]); i++) {
        vec3_t inside = {100, 200, 0}, outside = {200, 200, 0}, far = {300, 200, 0};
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
        trace = PM_PlayerTrace(outside, far, MASK_PLAYERSOLID);
        assert(!trace.startsolid && trace.fraction == 1 && trace.endpos[0] == far[0]);
        trace = PM_PlayerTrace(outside, inside, MASK_PLAYERSOLID);
        assert(!trace.startsolid && trace.entnum == 1);
        assert(fabs(trace.endpos[0] - 132) < 0.1 && fabs(trace.endpos[1] - 200) < 0.1);
        assert(fabs(trace.plane.normal[0] - 1) < 0.001);

        /* Water and ladder volumes must not report contents the player isn't in. */
        pmove.physents[1].forcecontentsmask = CONTENTBIT_LADDER;
        assert(PM_ExtraBoxContents(inside) == CONTENTBIT_LADDER);
        assert(PM_ExtraBoxContents(outside) == 0);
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
