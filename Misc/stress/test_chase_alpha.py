"""Move the real chase camera towards the player it looks at.

The player fades as the camera gets close and is hidden once it's too close.
chase_back can be 0, which leaves the camera above or at the player's eyes.

Run: python3 Misc/stress/test_chase_alpha.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
chase = (ROOT / "Quake/chase.c").read_text()
start = chase.index("void Chase_UpdateForDrawing (void)")

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

client_state_t cl;
refdef_t r_refdef;
cvar_t chase_back, chase_up, chase_right, chase_active;
static entity_t entities[2];
static float camera_distance;

static qboolean Chase_IsTopDownMode(int mode) { return false; }
static qboolean Chase_IsNorthLockedMode(int mode) { return false; }
void AngleVectors(vec3_t angles, vec3_t forward, vec3_t right, vec3_t up) {
    memset(forward, 0, sizeof(vec3_t)); memset(right, 0, sizeof(vec3_t)); memset(up, 0, sizeof(vec3_t));
    forward[0] = right[1] = up[2] = 1;
}
void VectorAngles(const vec3_t forward, float *up, vec3_t angles) { }
vec_t VectorLength(const vec3_t v) { return sqrt(DotProduct(v, v)); }
float VecLength2(vec3_t a, vec3_t b) { vec3_t d; VectorSubtract(a, b, d); return VectorLength(d); }
/* A wall behind the player at camera_distance. */
void TraceLine(vec3_t start, vec3_t end, float pushoff, vec3_t impact) {
    if (end != impact || !pushoff) { VectorCopy(end, impact); return; }
    impact[0] = q_max(end[0], start[0] - camera_distance);
}
'''
source += chase[start:chase.index("\n}", start) + 2]
source += r'''
static byte player_alpha(float back, float up, float distance) {
    memset(r_refdef.vieworg, 0, sizeof(r_refdef.vieworg));
    chase_back.value = back;
    chase_up.value = up;
    camera_distance = distance;
    entities[1].alpha = 77;
    Chase_UpdateForDrawing();
    return entities[1].alpha;
}

int main(void) {
    cl.entities = entities;
    cl.viewentity = 1;
    assert(player_alpha(200, 0, 0) == ENTALPHA_ZERO);
    assert(player_alpha(200, 0, 12) == ENTALPHA_ZERO && "opaque at close range");
    assert(player_alpha(200, 0, 50) == ENTALPHA_ENCODE(0.25f));
    assert(player_alpha(200, 0, 150) == ENTALPHA_ONE);
    assert(player_alpha(200, 0, 999) == ENTALPHA_ONE);
    assert(player_alpha(0, 0, 999) == ENTALPHA_ZERO);
    assert(player_alpha(0, 30, 999) == ENTALPHA_ONE);
    puts("PASS: the chase camera fades and hides the player up close");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-chase-") as temporary:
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
