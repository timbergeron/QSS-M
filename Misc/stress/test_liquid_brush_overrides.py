#!/usr/bin/env python3
"""Check that QuakeC can refresh submersion after a player dies."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'
physics = (QUAKE / 'sv_phys.c').read_text()


def function(signature):
    start = physics.index(signature)
    return physics[start:physics.index('\n}', start) + 2] + '\n'


source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

THREAD_LOCAL qcvm_t *qcvm;
THREAD_LOCAL globalvars_t *pr_global_struct;
static globalvars_t globals;
static edict_t player;
static client_t client;
static int bsp_contents = CONTENTS_EMPTY;
static qboolean inside_liquid_brush = true;

int SV_PointContentsAllBsps(vec3_t point, edict_t *ent) { return bsp_contents; }

void PR_ExecuteProgram(func_t function)
{
    if (inside_liquid_brush && player.v.movetype != MOVETYPE_NOCLIP)
    {
        player.v.waterlevel = 3;
        player.v.watertype = CONTENTS_WATER;
    }
}
'''
source += function('static qboolean SV_ContentsIsFluid (')
source += function('static void SV_UpdateWaterLevel (')
source += function('void SV_RunPlayerPostThink (')
source += r'''
int main(void)
{
    static qcvm_t vm;
    qcvm = &vm;
    vm.edicts = client.edict = &player;
    pr_global_struct = &globals;

    player.v.movetype = MOVETYPE_WALK;
    SV_RunPlayerPostThink(&client);
    assert(client.forceunderwater && player.v.waterlevel == 3);

    player.v.movetype = MOVETYPE_TOSS;
    SV_RunPlayerPostThink(&client);
    SV_RunPlayerPostThink(&client);
    assert(client.forceunderwater && player.v.waterlevel == 3);

    inside_liquid_brush = false;
    SV_RunPlayerPostThink(&client);
    assert(!client.forceunderwater && player.v.waterlevel == 0);

    inside_liquid_brush = true;
    SV_RunPlayerPostThink(&client);
    player.v.movetype = MOVETYPE_NOCLIP;
    SV_RunPlayerPostThink(&client);
    assert(!client.forceunderwater && player.v.waterlevel == 0);

    player.v.movetype = MOVETYPE_TOSS;
    SV_RunPlayerPostThink(&client);
    bsp_contents = CONTENTS_WATER;
    SV_RunPlayerPostThink(&client);
    assert(!client.forceunderwater && player.v.waterlevel == 3);

    puts("PASS: liquid-brush override through death, exit, noclip, and BSP water");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-liquid-brush-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-o', 'test'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
