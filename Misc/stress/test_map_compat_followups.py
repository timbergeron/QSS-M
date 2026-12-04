#!/usr/bin/env python3
"""Exercise last-leaf efrag clearing, double ED_Free, the whole-weapon stat and game-change centerprints."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'


def function(name, signature):
    text = (QUAKE / name).read_text()
    start = text.index(signature)
    end = text.index('\n}\n', start) + 3
    return text[start:end]


# R_NewMap clears every leaf the world draw loop visits (leafs[1..numleafs])
newmap = function('gl_rmisc.c', 'static void R_NewMap_Load (void)\n{')
assert re.search(r'for \(i=0 ; i<=cl\.worldmodel->numleafs ; i\+\+\)\s*cl\.worldmodel->leafs\[i\]\.efrags = NULL;', newmap)
world = (QUAKE / 'r_world.c').read_text()
assert world.count('leaf = &cl.worldmodel->leafs[1];\n\tfor (i=0 ; i<cl.worldmodel->numleafs ; i++, leaf++)') >= 1

# the active weapon goes out whole when the clientdata byte would truncate it
clientdata = function('sv_main.c', 'void SV_WriteClientdataToMessage (')
# one validated int feeds the byte, the expansion-pack bit scan and the resend; the raw
# float is never converted in the writer itself
validated = clientdata.index('activeweapon = SV_ActiveWeapon (ent);')
assert validated < clientdata.index('MSG_WriteByte (msg, activeweapon);')
assert validated < clientdata.index('if ( activeweapon & (1u<<i) )')
assert validated < clientdata.index('if (standard_quake)\n\t\tSV_WriteWholeActiveWeapon (activeweapon, msg);')
assert not [l for l in clientdata.splitlines() if re.search(r'ent->v\.weapon\b', l) and not l.lstrip().startswith('//')]
parse = function('cl_parse.c', 'static void CL_ParseClientdata (')
assert 'CL_SetHudStat(STAT_ACTIVEWEAPON, activeweapon);' in parse

# a game change and any new client state (connect, playdemo, Host_Error) drop the
# centerprint; a plain disconnect doesn't, so a kick reason stays readable
game = function('common.c', 'static void COM_Game_f (void)')
assert game.index('Host_ShutdownServer(true);') < game.index('SCR_CenterPrintClear ();') < game.index('Host_WriteConfiguration ();')
assert 'SCR_CenterPrintClear ();' in function('cl_main.c', 'void CL_ClearState (void)')
disconnect = function('cl_main.c', 'void CL_Disconnect (void)')
assert 'scr_centertime_off' not in disconnect and 'SCR_CenterPrintClear' not in disconnect

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

server_t sv;
THREAD_LOCAL qcvm_t *qcvm;
edict_t *bbox_focus;
vec3_t vec3_origin;
static int unlinks, notes;
static edict_t edicts[2];

void SV_UnlinkEdict(edict_t *ent) { ++unlinks; }
char scr_centerstring[1024];
float scr_centertime_off;
int scr_center_lines, scr_center_maxcols;
static int written[8], nwritten;
void MSG_WriteByte(sizebuf_t *sb, int c) { written[nwritten++] = c; sb->cursize += 1; }
void MSG_WriteLong(sizebuf_t *sb, int c) { written[nwritten++] = c; sb->cursize += 4; }
void Con_DPrintf(const char *fmt, ...) { ++notes; }
int NUM_FOR_EDICT(edict_t *e) { return e - edicts; }
'''
source += function('pr_edict.c', 'void ED_Free (edict_t *ed)')
source += function('sv_main.c', 'static int SV_ActiveWeapon (')
source += function('sv_main.c', 'static void SV_WriteWholeActiveWeapon (')
source += function('gl_screen.c', 'void SCR_CenterPrintClear (void)')
source += r'''

int main(void)
{
    static qcvm_t vm;

    qcvm = &vm;
    vm.time = 5;
    edicts[1].v.model = 7;
    bbox_focus = &edicts[1];
    ED_Free(&edicts[1]);
    assert(edicts[1].free && edicts[1].freetime == 5 && unlinks == 1 && !bbox_focus && !notes);
    assert(edicts[1].v.model == 0 && edicts[1].v.nextthink == -1);

    // a second free changes nothing: the reuse delay keeps its original start
    vm.time = 9;
    vm.pushcache_valid = true;
    bbox_focus = &edicts[0];
    ED_Free(&edicts[1]);
    assert(edicts[1].freetime == 5 && unlinks == 1 && notes == 1 && vm.pushcache_valid && bbox_focus == &edicts[0]);

    // whole active weapon: invalid floats become 0 once, and only values the clientdata
    // byte would cut go out again, as a long
    {
        static const struct { float weapon; int value, resend; } cases[] = {
            {0, 0, 0}, {1, 1, 0}, {128, 128, 0}, {255, 255, 0}, {256, 256, 256}, {4096, 4096, 4096},
            {1 << 23, 1 << 23, 1 << 23}, {-1, -1, -1}, {300.75f, 300, 300}, {3e9f, 0, 0},
            {-3e9f, 0, 0}, {2147483648.f, 0, 0}, {-2147483648.f, 0, 0}, {INFINITY, 0, 0},
            {-INFINITY, 0, 0}, {NAN, 0, 0},
        };
        edict_t ent;
        sizebuf_t msg;
        int i;

        for (i = 0; i < (int)countof(cases); i++)
        {
            memset(&ent, 0, sizeof(ent));
            memset(&msg, 0, sizeof(msg));
            nwritten = 0;
            ent.v.weapon = cases[i].weapon;
            msg.maxsize = 64;
            assert(SV_ActiveWeapon(&ent) == cases[i].value);
            SV_WriteWholeActiveWeapon(SV_ActiveWeapon(&ent), &msg);
            if (cases[i].resend)
                assert(nwritten == 3 && written[0] == svc_updatestat && written[1] == STAT_ACTIVEWEAPON &&
                       written[2] == cases[i].resend && msg.cursize == 6);
            else
                assert(nwritten == 0);
        }
        // no room: skip it rather than overflow the datagram
        memset(&msg, 0, sizeof(msg));
        nwritten = 0;
        msg.maxsize = 10;
        msg.cursize = 5;
        SV_WriteWholeActiveWeapon(4096, &msg);
        assert(nwritten == 0);
    }

    // the text goes with the timer, since intermission and finale drawing ignore the timer
    strcpy(scr_centerstring, "welcome to arcane dimensions");
    scr_centertime_off = 999999;
    scr_center_lines = scr_center_maxcols = 3;
    SCR_CenterPrintClear();
    assert(!scr_centerstring[0] && !scr_centertime_off && !scr_center_lines && !scr_center_maxcols);

    puts("PASS: last-leaf efrags, double ED_Free, whole active weapon, game-change centerprint");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-map-compat-followups-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-fsanitize=float-cast-overflow', '-fno-sanitize-recover=all', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-o', 'test', '-lm'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
