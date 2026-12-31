"""Run the real QuakeC vector scaling.

fteqcc compiles v = v * v_x to one statement that overwrites its own scalar.

Run: python3 Misc/stress/test_qc_value_ranges.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
execute = (ROOT / "Quake/pr_exec.c").read_text()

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
source += r'''
int main(void) {
    static const vec3_t v = {2, 3, 4};

    for (int component = 0; component < 3; component++)
    for (int swap = 0; swap < 2; swap++)
    for (int target = 1; target < 8; target += 6) {
        VectorCopy(v, globals + 1);
        if (swap) run(OP_MUL_FV, 1 + component, 1, target);
        else run(OP_MUL_VF, 1, 1 + component, target);
        for (int i = 0; i < 3; i++)
            assert(globals[target + i] == v[i] * v[component]);
    }

    puts("PASS: vector scaling reads its scalar once");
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
