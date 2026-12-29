#!/usr/bin/env python3
"""Exercise scripted camera input, pitch drift, teleport roll, the eyecam angle filter, and demo teleports."""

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


def between(filename, start, end):
    source = (QUAKE / filename).read_text()
    start = source.index(start)
    return source[start:source.index(end, start)]


source = r'''
#include "quakedef.h"
#include "q_ctype.h"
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
cvar_t cl_anglespeedkey, cl_minpitch, cl_maxpitch, cl_maxroll, cl_nolerp;
static unsigned int view_snaps;
static scoreboard_t scores[2];
static const char cl_empty_userinfo[] = "";

void Con_DPrintf(const char *fmt, ...) { (void)fmt; }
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
source += function('mathlib.c', 'float NormalizeAngle (')
source += function('mathlib.c', 'float AngleDifference (')
source += between('cl_main.c', '#define SMOOTHCAM_TAU', 'void CL_RelinkEntities (void)\n{')
source += function('common.c', 'int q_strcasecmp(')
source += function('common.c', 'const char *Info_GetKey(')
source += function('cl_main.c', 'const char *CL_GetSafeUserinfoForClientSlot(')
source += function('cl_main.c', 'const char *CL_GetSafeRealViewEntityUserinfo(')
source += function('cl_parse.c', 'void CL_UpdateEyecam (')
source += r'''
static struct { qboolean backstop; } demo_rewind;
static float float_noswap(float f) { return f; }
float (*LittleFloat)(float) = float_noswap;
static float demo_next[4];
static qofs_t demo_pos;
static int demo_reads;
static int CL_GetDemoSeekEndOffset (void) { return cls.demo_file_length; }
qofs_t FS_ftell(fshandle_t *fh) { (void)fh; return demo_pos; }
int FS_fseek(fshandle_t *fh, qofs_t offset, int whence) { (void)fh; (void)whence; demo_pos = offset; return 0; }
size_t FS_fread(void *ptr, size_t size, size_t nmemb, fshandle_t *fh)
{
    (void)fh;
    memcpy(ptr, demo_next, size * nmemb);
    demo_pos += size * nmemb;
    demo_reads++;
    return nmemb;
}
'''
source += function('cl_demo.c', 'static float CL_DemoAngleGap (')
source += function('cl_demo.c', 'static qboolean CL_DemoWentTo (')
source += function('cl_demo.c', 'void CL_DemoSetAngle (')
source += r'''
// One svc_setangle at the given time, from yaw 0 to yaw. Returns what the view lerps between.
static void demo_setangle(double time, float yaw, float next_yaw, float *from, float *to)
{
    cl.mtime[0] = time;
    set_angles(cl.mviewangles[0], 0, 0, 0);
    set_angles(cl.mviewangles[1], 0, cls.demospeed < 0 ? next_yaw : 0, 0);
    set_angles(cl.viewangles, 0, yaw, 0);
    set_angles(demo_next + 1, 0, next_yaw, 0);
    demo_pos = 100;
    demo_reads = 0;
    cls.demo_offset_current++;
    CL_DemoSetAngle();
    assert(demo_pos == 100);
    *from = cl.mviewangles[1][YAW];
    *to = cl.mviewangles[0][YAW];
}

static void test_demo_setangle(void)
{
    float from, to;

    cls.demoplayback = true;
    cls.demospeed = 1;
    cls.demo_file_length = 1000;
    cl.last_setangle_mtime = 0;

    // A lone teleport cuts, also if the player turned a bit by the next message.
    demo_setangle(10, 60, 60, &from, &to);
    assert(from == 60 && to == 60);
    demo_setangle(20, -170, 170, &from, &to);
    assert(from == -170 && to == -170);

    // Angles the next message doesn't go on from are left alone.
    demo_setangle(30, 60, 0, &from, &to);
    assert(from == 0 && to == 0);
    demo_setangle(40, 170, 90, &from, &to);
    assert(from == 0 && to == 0);
    demo_setangle(50, 60, NAN, &from, &to);
    assert(from == 0 && to == 0);

    // An eyecam's stream keeps lerping without touching the file, except for jumps.
    demo_setangle(60, 20, 20, &from, &to);
    demo_setangle(60.1, 20, 20, &from, &to);
    assert(from == 0 && to == 0 && !demo_reads);
    demo_setangle(60.2, 120, 120, &from, &to);
    assert(from == 120 && to == 120);
    // some proxies send several messages at the same server time
    demo_setangle(60.2, 20, 20, &from, &to);
    assert(from == 0 && to == 0 && !demo_reads);

    // Rewinding undoes the message: cut to the angles from before it, even
    // right after playing it, and keep lerping a stream.
    demo_setangle(70, 60, 60, &from, &to);
    cls.demospeed = -1;
    cls.demo_offset_current--;
    demo_setangle(70, 60, 60, &from, &to);
    assert(from == 0 && to == 0 && !demo_reads);
    demo_setangle(69.9, 20, 20, &from, &to);
    assert(from == 20 && to == 0);

    // The first message stays applied when the rewind stops at it.
    demo_rewind.backstop = true;
    demo_setangle(50, 60, 60, &from, &to);
    assert(from == 60 && to == 60);
    demo_rewind.backstop = false;

    // Nothing to compare with at the end of the demo.
    cls.demospeed = 1;
    cls.demo_file_length = 110;
    demo_setangle(80, 60, 60, &from, &to);
    assert(from == 0 && to == 0 && !demo_reads);
    cls.demoplayback = false;
}
'''
source += r'''
#define TICK .025
static double since_snapshot;

static void filter_start(void)
{
    memset(&cl, 0, sizeof(cl));
    cls.demoplayback = false;
    cl_smoothcam_cubic.value = 2;
    in_attack.state = 0;
    cl.eyecam = true;
    cl.viewentity = 1;
    cl.mtime[0] = host_time;
}

// a snapshot, as svc_setangle and the end of the message leave it
static void snapshot(float pitch, float yaw)
{
    cl.mtime[1] = cl.mtime[0];
    cl.mtime[0] += TICK;
    VectorCopy(cl.mviewangles[0], cl.mviewangles[1]);
    set_angles(cl.mviewangles[0], pitch, yaw, 0);
    VectorCopy(cl.mviewangles[0], cl.viewangles);
    CL_SmoothcamCheckJump();
    cl.last_setangle_mtime = cl.mtime[0];
    cl.last_angle_time = host_time + .3;
    since_snapshot = 0;
}

static float frame(double seconds)
{
    host_frametime = seconds;
    host_time += seconds;
    since_snapshot += seconds;
    CL_InterpolateViewAngles((float)q_min(1, since_snapshot / TICK));
    CL_SmoothcamFilter();
    return cl.lerpangles[YAW];
}

static float hold(float yaw, int ticks)
{
    float drawn = 0;
    while (ticks--)
    {
        snapshot(0, yaw);
        for (int i = 0; i < 6; i++)
            drawn = frame(TICK / 6);
    }
    return drawn;
}

static qboolean near(float a, float b) { return fabsf(AngleDifference(a, b)) < .1f; }

static void test_filter(void)
{
    // trails a steady turn by about 2 * SMOOTHCAM_TAU, whatever the frame rate
    static const int frames[] = {1, 2, 6, 25};
    for (int k = 0; k < 4; k++)
    {
        float yaw = 0, drawn = 0;
        filter_start();
        hold(0, 10);
        for (int tick = 0; tick < 40; tick++)
        {
            snapshot(0, yaw = AngleDifference(yaw + 10, 0));
            for (int i = 0; i < frames[k]; i++)
                drawn = frame(TICK / frames[k]);
        }
        float lag = AngleDifference(yaw, drawn) / 400;
        assert(lag > (frames[k] == 1 ? .025f : .033f) && lag < .0405f);
    }

    // no overshoot, and across 180 the short way
    filter_start();
    hold(179, 10);
    for (int tick = 0; tick < 20; tick++)
    {
        snapshot(0, -170);
        for (int i = 0; i < 6; i++)
        {
            float from = AngleDifference(frame(TICK / 6), 179);
            assert(from > -.01f && from < 11.01f);
        }
    }
    assert(near(cl.lerpangles[YAW], -170));

    // a jump cuts, even when a later packet in the same frame turns back
    filter_start();
    hold(0, 10);
    snapshot(0, 100);
    snapshot(0, 80);
    assert(near(frame(.004), 80));
    // a quick turn spread over the packets of one frame doesn't
    filter_start();
    hold(0, 10);
    snapshot(0, 50);
    snapshot(0, 100);
    assert(frame(.004) < 50);
    // nor does pitch stay behind
    filter_start();
    hold(0, 10);
    snapshot(-80, 0);
    snapshot(80, 0);
    frame(.004);
    assert(near(cl.lerpangles[PITCH], 80));
    // a teleport of the watched player, with a smaller turn
    filter_start();
    hold(0, 10);
    snapshot(0, 60);
    view_snaps++;
    assert(near(frame(.004), 60));

    // switching players cuts, with the angles in the same packet or the next
    for (int late = 0; late <= 1; late++)
    {
        filter_start();
        hold(0, 10);
        if (!late)
            snapshot(0, 60);
        cl.viewentity = 2;
        assert(near(frame(.004), late ? 0 : 60));
        frame(.004);
        for (int tick = 0; tick < 4; tick++)
        {
            snapshot(0, 60);
            for (int i = 0; i < 6; i++)
                assert(near(frame(TICK / 6), 60));
        }
    }

    // turning on while watching the same player carries on without a freeze
    filter_start();
    hold(0, 10);
    in_attack.state = 1;
    frame(.004);
    assert(!cl.smoothcam.active);
    in_attack.state = 0;
    snapshot(0, 5);
    float before = frame(.004);
    frame(.004);
    assert(cl.smoothcam.active && cl.lerpangles[YAW] > before);

    // angles too large to interpolate don't stay in the filter
    filter_start();
    hold(40, 10);
    float huge = 3e38f;
    while (fabsf(AngleDifference(huge, 40)) > 80)   // no jump to reset on
        huge = nextafterf(huge, 0);
    snapshot(0, huge);
    snapshot(0, -huge);
    assert(!cl.smoothcam.jumped && !isfinite(cl.mviewangles[0][YAW] - cl.mviewangles[1][YAW]));
    assert(isfinite(frame(.004)));
    snapshot(0, 45);
    assert(isfinite(frame(.004)));
    assert(near(hold(45, 20), 45));
    cl.mviewangles[0][PITCH] = NAN;
    frame(.004);
    cl.mviewangles[0][PITCH] = 0;
    assert(near(hold(45, 2), 45) && near(cl.lerpangles[PITCH], 0));

    // spinning doesn't wind up the state
    filter_start();
    for (int turn = 0; turn < 400; turn++)
        hold(AngleDifference(turn * 50.f, 0), 1);
    assert(fabsf(cl.smoothcam.pos[0][YAW]) <= 180 && fabsf(cl.smoothcam.pos[1][YAW]) <= 180);

    // lets go when the server stops sending angles, on +attack, in demos and in other modes
    filter_start();
    hold(10, 10);
    for (int tick = 0; tick < 5; tick++)
    {
        cl.mtime[0] += TICK;
        cl.viewangles[YAW] = 50;
        frame(TICK);
    }
    assert(!cl.smoothcam.active && cl.lerpangles[YAW] == 50);
    hold(10, 10);
    assert(cl.smoothcam.active);
    cls.demoplayback = true;
    frame(.004);
    assert(!cl.smoothcam.active);
    cls.demoplayback = false;
    for (int mode = -1; mode <= 1; mode++)
    {
        cl_smoothcam_cubic.value = (float)mode;
        frame(.004);
        assert(!cl.smoothcam.active);
    }
    cl_smoothcam_cubic.value = 0;
}

static qboolean eyecam(const char *userinfo)
{
    snprintf(scores[1].userinfo, sizeof(scores[1].userinfo), "%s", userinfo);
    CL_UpdateEyecam();
    return cl.eyecam;
}

static void test_eyecam_keys(void)
{
    memset(&cl, 0, sizeof(cl));
    cl.scores = scores;
    cl.maxclients = 2;
    cl.realviewentity = 2;
    cl.gametype = GAME_DEATHMATCH;
    assert(eyecam("\\*observer\\eyecam\\observing\\player"));
    assert(eyecam("\\observer\\eyecam\\observing\\player"));
    assert(!eyecam("\\observer\\chase\\observing\\player"));
    assert(!eyecam("\\observer\\eyecam\\observing\\off"));
    assert(!eyecam("\\observer\\eyecam"));
    assert(!eyecam(""));
    cl.realviewentity = 0;
    assert(!eyecam("\\observer\\eyecam\\observing\\player"));
}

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

    test_filter();
    test_eyecam_keys();
    test_demo_setangle();
    puts("PASS: cutscene input and pitch drift, armed teleport aim and roll, spectator and demo angles, eyecam filter, demo teleports");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-camera-angles-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', '-lm', '-o', 'test'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
