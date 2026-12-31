"""Run the real QuakeC vector scaling and entity byte encoders.

fteqcc compiles v = v * v_x to one statement that overwrites its own scalar, and
QuakeC can set colormod or scale to values a byte can't hold.

Run: python3 Misc/stress/test_qc_value_ranges.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
execute = (ROOT / "Quake/pr_exec.c").read_text()
server = (ROOT / "Quake/sv_main.c").read_text()

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

static float globals[16];
static dstatement_t statement, *st = &statement;
#define OPA ((eval_t *)&globals[(unsigned short)st->a])
#define OPB ((eval_t *)&globals[(unsigned short)st->b])
#define OPC ((eval_t *)&globals[(unsigned short)st->c])

static void run(int op, int a, int b, int c) {
    float scale;
    st->op = op; st->a = a; st->b = b; st->c = c;
    switch (op) {
'''
source += execute[execute.index("\tcase OP_MUL_FV:"):execute.index("\tcase OP_DIV_F:")]
source += "    }\n}\n"
start = server.index("static void SV_EncodeColormod (")
source += server[start:server.index("\n}", start) + 2]
source += r'''
int main(void) {
    static const vec3_t v = {2, 3, 4};
    vec3_t color = {10, -1, 0.5f}, bad = {NAN, INFINITY, 1};
    float scale;
    byte out[3], encoded;

    for (int component = 0; component < 3; component++)
    for (int swap = 0; swap < 2; swap++)
    for (int target = 1; target < 8; target += 6) {
        VectorCopy(v, globals + 1);
        if (swap) run(OP_MUL_FV, 1 + component, 1, target);
        else run(OP_MUL_VF, 1, 1 + component, target);
        for (int i = 0; i < 3; i++)
            assert(globals[target + i] == v[i] * v[component]);
    }

    SV_EncodeColormod(color, out);
    assert(out[0] == 255 && out[1] == 0 && out[2] == 16);
    SV_EncodeColormod(bad, out);
    assert(out[0] == 0 && out[1] == 0 && out[2] == 32);

    scale = 0; encoded = ENTSCALE_ENCODE(scale); assert(encoded == ENTSCALE_DEFAULT);
    scale = 2; encoded = ENTSCALE_ENCODE(scale); assert(encoded == 32);
    scale = 16; encoded = ENTSCALE_ENCODE(scale); assert(encoded == 255);
    scale = -1; encoded = ENTSCALE_ENCODE(scale); assert(encoded == 0);
    scale = NAN; encoded = ENTSCALE_ENCODE(scale); assert(encoded == ENTSCALE_DEFAULT);
    scale = INFINITY; encoded = ENTSCALE_ENCODE(scale); assert(encoded == ENTSCALE_DEFAULT);
    puts("PASS: vector scaling reads its scalar once and entity bytes don't wrap");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-qcrange-") as temporary:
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
