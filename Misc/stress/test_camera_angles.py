#!/usr/bin/env python3
"""Exercise scripted camera input, pitch drift, and teleport roll interpolation."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
QUAKE = ROOT / 'Quake'


def function(filename, signature):
    source = (QUAKE / filename).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

client_state_t cl;
client_static_t cls;
double host_time = 10, host_frametime = .01;
qboolean noclip_anglehack;
kbutton_t in_speed, in_strafe, in_left, in_right, in_klook, in_forward, in_back;
kbutton_t in_lookup, in_lookdown, in_attack;
cvar_t v_centerspeed, v_centermove, lookspring, cl_forwardspeed;
cvar_t cl_smoothcam_cubic, cl_alwaysrun, cl_yawspeed, cl_pitchspeed;
cvar_t cl_anglespeedkey, cl_minpitch, cl_maxpitch, cl_maxroll;

float anglemod(float value) { return value >= 0 ? value : value + 360.f; }
static void set_angles(vec3_t angles, float pitch, float yaw, float roll)
{
    angles[PITCH] = pitch;
    angles[YAW] = yaw;
    angles[ROLL] = roll;
}
'''
source += function('cl_input.c', 'float CL_KeyState (')
source += function('cl_input.c', 'qboolean CL_InCutscene (')
source += function('view.c', 'void V_StopPitchDrift (')
source += function('view.c', 'void V_StartPitchDrift (')
source += function('view.c', 'void V_DriftPitch (')
source += function('cl_input.c', 'void CL_AdjustAngles (')
source += function('cl_main.c', 'static qboolean CL_SmoothcamCubic (')
source += function('cl_main.c', 'static void CL_InterpolateViewAngles (')
source += r'''
int main(void)
{
    static qmodel_t weapon;
    cls.state = ca_connected;
    cls.signon = SIGNONS;
    cl.time = 5;
    cl.onground = true;
    cl.fullpitch = 1;
    cl_minpitch.value = -90;
    cl_maxpitch.value = cl_maxroll.value = 90;
    cl_yawspeed.value = cl_pitchspeed.value = 100;
    v_centerspeed.value = 500;
    set_angles(cl.viewangles, 30, 85, 15);

    // The first setangle in an unarmed snapshot is enough to lock a camera.
    assert(!CL_InCutscene());
    cl.mtime[0] = cl.last_setangle_mtime = 5;
    cl.setangle_hist_count = 1;
    cl.items = IT_INVISIBILITY;
    assert(!CL_InCutscene());
    cl.items = 0;
    assert(CL_InCutscene());
    in_left.state = 6;  // taps should be consumed while control is locked
    in_lookup.state = 6;
    CL_AdjustAngles();
    assert(cl.viewangles[PITCH] == 30 && cl.viewangles[YAW] == 85);
    assert(in_left.state == 0 && in_lookup.state == 0);

    // A pending centerview stops, and a second centerview has no effect.
    cl.pitchvel = 50;
    cl.driftmove = 1;
    V_DriftPitch();
    assert(cl.nodrift && !cl.pitchvel && !cl.driftmove);
    cl.time += .01;
    V_StartPitchDrift();
    assert(cl.nodrift && !cl.pitchvel);

    // A snapshot without setangle immediately restores normal look and drift.
    cl.mtime[0] += .05;
    assert(!CL_InCutscene());
    in_left.state = 1;
    CL_AdjustAngles();
    assert(cl.viewangles[YAW] == 86);
    V_StartPitchDrift();
    assert(!cl.nodrift && cl.pitchvel == 500);
    V_DriftPitch();
    assert(cl.viewangles[PITCH] == 25);

    // Armed, repeated view angles should ease roll but leave the aim live.
    cl.stats[STAT_WEAPON] = 1;
    cl.model_precache[1] = &weapon;
    cl.last_setangle_mtime = cl.mtime[0] = 6;
    cl.last_angle_time = host_time + .25;
    cl.mtime[1] = 5.95;
    cl.setangle_hist_count = 3;
    cl.setangle_hist[0].time = 5.90;
    cl.setangle_hist[1].time = 5.95;
    cl.setangle_hist[2].time = 6;
    set_angles(cl.setangle_hist[0].angles, 8, 39, 40);
    set_angles(cl.setangle_hist[1].angles, 10, 45, 30);
    set_angles(cl.setangle_hist[2].angles, 12, 51, 20);
    VectorCopy(cl.setangle_hist[1].angles, cl.mviewangles[1]);
    VectorCopy(cl.setangle_hist[2].angles, cl.mviewangles[0]);
    assert(!CL_InCutscene());
    cl.eyecam = true;
    CL_InterpolateViewAngles(.5f);
    assert(cl.lerpangles[PITCH] == 11 && cl.lerpangles[YAW] == 48);
    cl.eyecam = false;
    for (int cubic = 0; cubic <= 1; cubic++)
    {
        cl_smoothcam_cubic.value = (float)cubic;
        CL_InterpolateViewAngles(.5f);
        assert(cl.lerpangles[PITCH] == 25 && cl.lerpangles[YAW] == 86);
        assert(fabsf(cl.lerpangles[ROLL] - 25) < .001f);
    }

    // With no roll, preserve the existing continuous spectator interpolation.
    cl_smoothcam_cubic.value = 0;
    cl.mviewangles[0][ROLL] = cl.mviewangles[1][ROLL] = 0;
    CL_InterpolateViewAngles(.5f);
    assert(cl.lerpangles[PITCH] == 11 && cl.lerpangles[YAW] == 48);

    // Demo angles are interpolated normally even with a weapon and roll.
    cls.demoplayback = true;
    cl.mviewangles[0][ROLL] = 20;
    cl.mviewangles[1][ROLL] = 30;
    CL_InterpolateViewAngles(.5f);
    assert(cl.lerpangles[PITCH] == 11 && cl.lerpangles[YAW] == 48 && cl.lerpangles[ROLL] == 25);
    cl.stats[STAT_WEAPON] = 0;
    assert(!CL_InCutscene());
    puts("PASS: cutscene input and pitch drift, armed teleport aim and roll, spectator and demo angles");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-camera-angles-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-lm', '-o', 'test'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
