"""Deterministic unit tests for remote client low-latency network wakeups,
wait completion, rendered-frame effect time (cl.time - cl.oldtime), controller
look-speed parity, monotonic move timestamps, button edge preservation,
CVAR_PROTECTED enforcement, netfps_probe modeling, and cl_lowlatency 2 phase
steering over simulated links (jitter per direction, loss, hitches, RTT shifts).

Extracts the live functions directly from Quake/host.c, Quake/cl_main.c, and
Quake/cl_input.c so renames or regressions fail loudly.

Run with:
    python3 Misc/stress/test_net_scheduler.py
"""

from pathlib import Path
import os
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
host_src = (ROOT / "Quake/host.c").read_text(encoding="utf-8", errors="replace")
cl_main_src = (ROOT / "Quake/cl_main.c").read_text(encoding="utf-8", errors="replace")
cl_input_src = (ROOT / "Quake/cl_input.c").read_text(encoding="utf-8", errors="replace")
sys_unix_src = (ROOT / "Quake/sys_sdl_unix.c").read_text(encoding="utf-8", errors="replace")
net_main_src = (ROOT / "Quake/net_main.c").read_text(encoding="utf-8", errors="replace")
net_dgrm_src = (ROOT / "Quake/net_dgrm.c").read_text(encoding="utf-8", errors="replace")
in_sdl_src = (ROOT / "Quake/in_sdl.c").read_text(encoding="utf-8", errors="replace")
gl_rmain_src = (ROOT / "Quake/gl_rmain.c").read_text(encoding="utf-8", errors="replace")


def extract_function(text, declaration):
    start = text.index(declaration)
    depth = 0
    in_body = False
    i = start
    while i < len(text):
        ch = text[i]
        if ch == "{":
            depth += 1
            in_body = True
        elif ch == "}":
            depth -= 1
            if in_body and depth == 0:
                return text[start:i + 1] + "\n"
        i += 1
    raise RuntimeError(f"Could not find closing brace for {declaration}")


# Static assertions on cvar flags, input hooks, and socket reset invariants.
assert 'cl_lowlatency = {"cl_lowlatency", "0", CVAR_ARCHIVE | CVAR_PROTECTED}' in host_src or \
       'cl_lowlatency = {"cl_lowlatency", "1", CVAR_ARCHIVE | CVAR_PROTECTED}' in host_src, \
       "cl_lowlatency must be declared with CVAR_ARCHIVE | CVAR_PROTECTED"
assert 'gl_finish = {"gl_finish","0",CVAR_ARCHIVE};' in gl_rmain_src, \
       "gl_finish must be archived (CVAR_ARCHIVE)"

in_has_pending_src = extract_function(in_sdl_src, "qboolean IN_HasPendingEvents (void)")
assert "#if !defined(_WIN32)" in in_has_pending_src and "SDL_PumpEvents ();" in in_has_pending_src, \
       "IN_HasPendingEvents must pump SDL events on Linux/macOS"

key_down_src = extract_function(cl_input_src, "void KeyDown (kbutton_t *b)")
assert "b->downseq = ++key_down_seq;" in key_down_src, \
       "KeyDown must stamp monotonic downseq for cl_iDrive"

new_qsocket_src = extract_function(net_main_src, "qsocket_t *NET_NewQSocket (void)")
for field in ("reliable_min_rtt_cur", "reliable_min_rtt_prev",
              "reliable_min_rtt_cur_time", "reliable_min_rtt_prev_time",
              "reliable_rtt_bucket_start", "reliable_rtt_last_time",
              "lastSendWallTime"):
    assert f"sock->{field} = 0;" in new_qsocket_src, f"NET_NewQSocket must reset {field}"

assert "Cvar_SetCallback (&cl_lowlatency, CL_LowLatency_f);" in host_src, \
       "changing cl_lowlatency must restart the phase tracking"

phase_state = cl_main_src[cl_main_src.index("#define CL_PHASE_CMD_RING"):]
phase_state = phase_state[:phase_state.index("static cl_phase_state_t cl_phase;")] + "static cl_phase_state_t cl_phase;\n"

production = "\n".join([
    extract_function(net_dgrm_src, "static void Datagram_RecordAckRTT (qsocket_t *sock)"),
    extract_function(net_main_src, "double NET_QSocketGetMinAckRTT(const qsocket_t *s, double wall_now, double max_age)"),
    extract_function(host_src, "static void Max_Fps_f (cvar_t *var)"),
    extract_function(host_src, "static void Host_NetfpsProbe_RecordSend ("),
    extract_function(host_src, "static void Host_NetfpsProbe_Evaluate (int value, netfps_probe_eval_t *eval)"),
    extract_function(host_src, "static qboolean Host_RemoteNetWakeupActive (void)"),
    extract_function(host_src, "static qboolean Host_RemoteSignonFastWait (void)"),
    extract_function(host_src, "void Host_Throttle (double elapsed)"),
    extract_function(host_src, "qboolean Host_FilterTime (double time)"),
    extract_function(host_src, "static void Host_AccumulateInput (qboolean use_monotonic_dt)"),
    extract_function(host_src, "static void Host_ApplySendPhaseCorrection (double render_frametime)"),
    extract_function(host_src, "static qboolean Host_TryRemoteNetWakeup (void)"),
    extract_function(cl_main_src, "static void CL_ClampClientTimeToSnapshots (qboolean is_render_frame)"),
    extract_function(cl_main_src, "void CL_AdvanceClientTime (qboolean update_oldtime)"),
    extract_function(cl_main_src, "static void CL_PhaseRequestSweep (double wall_now)"),
    extract_function(cl_main_src, "static void CL_PhaseSetArm (cl_phase_arm_t arm, double wall_now)"),
    extract_function(cl_main_src, "static void CL_PhaseAdaptMargin ("),
    extract_function(cl_main_src, "static void CL_PhaseScoreTick (qboolean missed, double wall_now)"),
    extract_function(cl_main_src, "static void CL_PhaseJudgeTick (double wall_now, qboolean consecutive)"),
    extract_function(cl_main_src, "void CL_NoteServerSnapshot (double svtime, double wall_now)"),
    extract_function(cl_main_src, "void CL_NoteCmdSent (int seq, double wall_now)"),
    extract_function(cl_main_src, "void CL_NoteCmdAck (int seq, double wall_now)"),
    extract_function(cl_main_src, "void CL_LowLatency_f (cvar_t *var)"),
    extract_function(cl_main_src, "static double CL_PhaseIdle (cl_phase_status_t status)"),
    extract_function(cl_main_src, "double CL_ComputeSendPhaseCorrection (double send_wall, double net_interval)"),
    extract_function(cl_input_src, "float CL_KeyState (kbutton_t *key, qboolean isfinal)"),
    extract_function(cl_input_src, "void CL_BaseMove (usercmd_t *cmd, qboolean isfinal)"),
])


harness_prefix = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int qboolean;
typedef uint64_t Uint64;
#define true 1
#define false 0
#define q_min(a,b) ((a) < (b) ? (a) : (b))
#define q_max(a,b) ((a) > (b) ? (a) : (b))
#define CLAMP(a,b,c) ((b) < (a) ? (a) : (b) > (c) ? (c) : (b))

typedef struct { float value; } cvar_t;
typedef struct { int down[2]; int state; double downtime; double uptime; uint64_t downseq; } kbutton_t;
typedef struct { float viewangles[3]; float forwardmove; float sidemove; float upmove; } usercmd_t;
#define Q_memset memset
#define VectorCopy(a,b) do { (b)[0]=(a)[0]; (b)[1]=(a)[1]; (b)[2]=(a)[2]; } while (0)
static cvar_t cl_forwardspeed = {200.0f}, cl_backspeed = {200.0f}, cl_sidespeed = {350.0f};
static cvar_t cl_upspeed = {200.0f}, cl_noclip_speed = {600.0f}, cl_iDrive = {1.0f};
static cvar_t cl_alwaysrun = {1.0f}, cl_movespeedkey = {2.0f};
static kbutton_t in_strafe, in_right, in_left, in_moveright, in_moveleft;
static kbutton_t in_up, in_down, in_klook, in_forward, in_back, in_speed;
static qboolean CL_FastNoclipActive (void) { return false; }
float CL_KeyState (kbutton_t *key, qboolean isfinal);

enum { ca_disconnected, ca_connected };
#define SIGNONS 4
#define NETFPS_PROBE_MAX_SAMPLES 4096

typedef struct
{
	qboolean	active;
	qboolean	local_server;
	qboolean	independent_wakeup;
	qboolean	remote_predinfo;
	qboolean	remote_pmove_seen;
	double		start_time;
	double		last_frame_time;
	double		last_work_dt;
	double		duration;
	double		target_netfps;
	int			frames;
	int			intervals;
	double		sum_dt;
	double		min_dt;
	double		max_dt;
	int			clamped_intervals;
	int			sample_count;
	qboolean	sample_limit_hit;
	double		samples[NETFPS_PROBE_MAX_SAMPLES];
	double		work_samples[NETFPS_PROBE_MAX_SAMPLES];
} netfps_probe_t;

typedef struct
{
	int			value;
	int			sends;
	double		effective_netfps;
	double		avg_send_dt;
	double		min_send_dt;
	double		max_send_dt;
	double		send_jitter;
	double		min_window_netfps;
	double		avg_late;
	double		max_late;
} netfps_probe_eval_t;

static netfps_probe_t netfps_probe;
static cvar_t host_maxfps = {250.0f};
static cvar_t host_timescale = {0.0f};
static cvar_t host_framerate = {0.0f};
static cvar_t pq_lag = {0.0f};
static cvar_t cl_lowlatency = {0.0f};

typedef struct qsocket_s
{
	qboolean		disconnected;
	int				driver;
	double			lastSendTime;
	double			reliable_srtt;
	double			reliable_rttvar;
	double			reliable_min_rtt_cur;
	double			reliable_min_rtt_prev;
	double			reliable_min_rtt_cur_time;
	double			reliable_min_rtt_prev_time;
	double			reliable_rtt_bucket_start;
	double			reliable_rtt_last_time;
	double			lastSendWallTime;
	unsigned int	reliable_resends;
	unsigned int	reliable_backoff;
} qsocket_t;

#define NET_RTO_MAX 3.0
#define IS_LOOP_DRIVER(d) ((d) == 0)
static double net_time = 0.0;
static qsocket_t mock_sock;

static struct { int state, signon, demoplayback, timedemo; qsocket_t *netcon; } cls = {ca_connected, SIGNONS, 0, 0, &mock_sock};
static struct { int active; } sv = {0};
static struct { double time, oldtime, mtime[2], lastcmdtime; float viewangles[3]; } cl = {0.0, 0.0, {0.0, 0.0}, 0.0, {0.0f, 0.0f, 0.0f}};
static qboolean isDedicated = false;
static cvar_t sys_ticrate = {0.05f};
static qboolean netdiag_active = false;
static double realtime = 0.0, oldrealtime = 0.0, host_frametime = 0.0;
static int host_framecount = 1;
static float host_netinterval = 1.0f / 72.0f;
static double host_net_accumtime = 0.0;
static double host_input_time = 0.0;
static int host_last_wait_wake = 0;
static int host_early_wake_streak = 0;
static double cl_last_advance_realtime = 0.0;
static double cl_last_render_time = 0.0;
static double idle_interval = 0.0;
static qboolean local_signon = false;

#define SYS_WAIT_TIMEOUT 0
#define SYS_WAIT_EVENT   1
#define SYS_WAIT_INPUT   2
''' + phase_state + r'''
static double now_clock = 0.0;
static Uint64 precise_ns = 0;
static int coarse_ms = 0;
static double accumulated_input_dt = 0.0;
static double send_look_dt = 0.0;
static int send_calls = 0;
static int waited_calls = 0;
static int flush_calls = 0;
static int starved_calls = 0;
static double last_send_stamp = 0.0;
static double send_dt_sum = 0.0;
static double max_send_err = 0.0;
static int backward_cmd_stamps = 0;

static qboolean Host_LocalSignon (void) { return local_signon; }
static double Host_IdleFrameInterval (void) { return idle_interval; }
static double Host_FrameInterval (void)
{
	if (host_maxfps.value > 0.0f && !cls.timedemo)
		return 1.0 / host_maxfps.value;
	return idle_interval;
}
static void SDL_Delay (unsigned ms) { coarse_ms += (int)ms; now_clock += ms / 1000.0; }
static void SDL_DelayPrecise (Uint64 ns) { precise_ns += ns; now_clock += ns / 1e9; }
static double mock_lag_delay = 0.0;
static double mock_next_lag_time = -1.0;
static qboolean mock_has_queued_lag = false;
static double CL_GetActiveLagDelay (void) { return pq_lag.value > 0.0f ? pq_lag.value / 1000.0 : mock_lag_delay; }
static qboolean CL_HasQueuedLagMoves (void) { return mock_has_queued_lag; }
static double CL_NextLagMoveTime (void) { return mock_next_lag_time; }
static double Sys_DoubleTime (void) { return now_clock; }
static int Sys_WaitForInputOrEvent (double timeout_seconds, void *wait_handle) { (void)timeout_seconds; (void)wait_handle; return -1; }
static qboolean Sys_HasPendingActionInput (void) { return false; }
static void *NET_QSocketGetReadEvent (const void *s) { (void)s; return NULL; }
static void NET_QSocketResetReadEvent (void) {}
static qboolean NET_QSocketHasPendingRead (const void *s) { (void)s; return false; }
static qboolean NET_PortPingProbe_IsPairing (void) { return false; }
double NET_QSocketGetMinAckRTT(const qsocket_t *s, double wall_now, double max_age);
double CL_ComputeSendPhaseCorrection (double send_wall, double net_interval);
static void CL_AdvanceTime (void) { cl.oldtime = cl.time; cl.time += host_frametime; }
static void NetDiag_Starved (void) { starved_calls++; }
static void Con_Printf (const char *fmt, ...) { (void)fmt; }
static void Con_Warning (const char *fmt, ...) { (void)fmt; }
static void Key_UpdateForDest (void) {}
static void IN_UpdateInputMode (void) {}
static void Sys_SendKeyEvents (void) {}
static void Cbuf_Execute (void) {}
static void CL_FlushReliable (void) { flush_calls++; }
static void Cbuf_Waited (void) { waited_calls++; }

static void CL_AccumulateCmd (void)
{
	accumulated_input_dt += host_frametime;
}

static void CL_SendCmd (void)
{
	double servertime = cl.time;
	/* Mirrors CL_FinishMove's monotonic guard under cl_lowlatency. */
	if (cl_lowlatency.value > 0 && !sv.active &&
		cl.lastcmdtime > 0.0 && servertime < cl.lastcmdtime &&
		cl.lastcmdtime - servertime < 0.5)
		servertime = cl.lastcmdtime;
	if (cl.lastcmdtime > 0.0 && servertime < cl.lastcmdtime)
		backward_cmd_stamps++;
	cl.lastcmdtime = servertime;

	/* Mirrors IN_Move(&cmd) inside CL_SendCmd using host_frametime. */
	send_look_dt += host_frametime;

	if (send_calls > 0)
	{
		double sdt = now_clock - last_send_stamp;
		double err = fabs (sdt - host_netinterval);
		send_dt_sum += sdt;
		if (err > max_send_err)
			max_send_err = err;
	}
	last_send_stamp = now_clock;
	send_calls++;
}

static void CL_ClampClientTimeToSnapshots (qboolean is_render_frame);
void CL_AdvanceClientTime (qboolean update_oldtime);

static int CL_ReadFromServerPackets (qboolean advance_time, qboolean update_oldtime)
{
	if (advance_time)
		CL_AdvanceClientTime (update_oldtime);
	if (cl_lowlatency.value > 0 && !sv.active && !cls.demoplayback)
		CL_ClampClientTimeToSnapshots (update_oldtime);
	return 0;
}
'''

tests = r'''
static void reset_state (void)
{
	memset (&netfps_probe, 0, sizeof(netfps_probe));
	host_maxfps.value = 250.0f;
	host_timescale.value = 0.0f;
	host_framerate.value = 0.0f;
	pq_lag.value = 0.0f;
	mock_lag_delay = 0.0;
	mock_next_lag_time = -1.0;
	mock_has_queued_lag = false;
	cl_lowlatency.value = 0.0f;
	cls.state = ca_connected;
	cls.signon = SIGNONS;
	cls.demoplayback = 0;
	cls.timedemo = 0;
	sv.active = 0;
	cl.time = 0.0;
	cl.oldtime = 0.0;
	cl.mtime[0] = 0.0;
	cl.mtime[1] = 0.0;
	cl.lastcmdtime = 0.0;
	isDedicated = false;
	netdiag_active = false;
	realtime = 0.0;
	oldrealtime = 0.0;
	host_frametime = 0.0;
	host_framecount = 1;
	host_netinterval = 1.0f / 72.0f;
	host_net_accumtime = 0.0;
	host_input_time = 0.0;
	host_last_wait_wake = 0;
	host_early_wake_streak = 0;
	cl_last_advance_realtime = 0.0;
	cl_last_render_time = 0.0;
	memset (&cl_phase, 0, sizeof (cl_phase));
	memset (&mock_sock, 0, sizeof (mock_sock));
	mock_sock.driver = 1;
	cls.netcon = &mock_sock;
	net_time = 0.0;
	idle_interval = 0.0;
	local_signon = false;
	now_clock = 0.0;
	precise_ns = 0;
	coarse_ms = 0;
	accumulated_input_dt = 0.0;
	send_look_dt = 0.0;
	send_calls = 0;
	waited_calls = 0;
	flush_calls = 0;
	starved_calls = 0;
	last_send_stamp = 0.0;
	send_dt_sum = 0.0;
	max_send_err = 0.0;
	backward_cmd_stamps = 0;
}

static void test_guardrails (void)
{
	reset_state ();
	assert (!Host_RemoteNetWakeupActive ());

	cl_lowlatency.value = 1.0f;
	assert (Host_RemoteNetWakeupActive ());

	sv.active = 1;
	assert (!Host_RemoteNetWakeupActive ());
	sv.active = 0;

	cls.demoplayback = 1;
	assert (!Host_RemoteNetWakeupActive ());
	cls.demoplayback = 0;

	cls.timedemo = 1;
	assert (!Host_RemoteNetWakeupActive ());
	cls.timedemo = 0;

	cls.signon = 2;
	assert (!Host_RemoteNetWakeupActive ());
	cls.signon = SIGNONS;

	isDedicated = true;
	assert (!Host_RemoteNetWakeupActive ());
	isDedicated = false;

	idle_interval = 1.0 / 60.0;
	assert (!Host_RemoteNetWakeupActive ());
	idle_interval = 0.0;

	host_netinterval = 0.0f;
	assert (!Host_RemoteNetWakeupActive ());
}

static void test_wakeup_wait_effects_and_controller_parity (void)
{
	const float caps[] = {120.0f, 144.0f, 240.0f, 250.0f};
	unsigned c;

	for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
	{
		double sampled = 0.0;
		double render_effect_time = 0.0;
		double min_render_dt = 1e9, max_render_dt = 0.0;
		int render_frames = 0;
		int loop;

		reset_state ();
		cl_lowlatency.value = 1.0f;
		host_maxfps.value = caps[c];
		host_netinterval = 1.0f / 72.0f;

		for (loop = 0; loop < 5000 && now_clock < 2.0; loop++)
		{
			double stamp = now_clock;
			double delta = stamp - sampled;
			sampled = stamp;

			host_net_accumtime += CLAMP (0.0, delta, 0.2);
			if (!Host_FilterTime (delta))
			{
				if (Host_TryRemoteNetWakeup ())
					now_clock += 0.00005; /* 50 us wakeup work */
			}
			else
			{
				qboolean remote_wakeup;
				render_frames++;
				CL_ReadFromServerPackets (true, true);
				remote_wakeup = Host_RemoteNetWakeupActive ();
				Host_AccumulateInput (remote_wakeup);
				if (host_net_accumtime >= host_netinterval)
				{
					double realft = host_frametime;
					host_net_accumtime -= host_netinterval;
					if (host_net_accumtime >= host_netinterval)
						host_net_accumtime = fmod (host_net_accumtime, host_netinterval);
					host_frametime = host_netinterval;
					CL_SendCmd ();
					host_frametime = realft;
					Cbuf_Waited ();
				}
				CL_FlushReliable ();

				/* Rendered-frame effects see (cl.time - cl.oldtime). */
				{
					double eff_dt = cl.time - cl.oldtime;
					render_effect_time += eff_dt;
					if (render_frames > 1)
					{
						if (eff_dt < min_render_dt) min_render_dt = eff_dt;
						if (eff_dt > max_render_dt) max_render_dt = eff_dt;
					}
				}
				cl_last_render_time = cl.time;
				now_clock += 0.0004; /* 0.4 ms render work */
			}
			Host_Throttle (now_clock - stamp);
		}

		/* 1. True 72 Hz sends and wait completions (fixes wait stall bug). */
		assert (send_calls >= 140 && send_calls <= 146);
		assert (waited_calls == send_calls);
		assert (fabs ((send_dt_sum / (send_calls - 1)) - host_netinterval) < 0.0001);
		assert (max_send_err < 0.0006);

		/* 2. Rendered-frame visual effects see 100% of elapsed time, evenly! */
		assert (fabs (render_effect_time - cl_last_render_time) < 1e-6);
		assert (render_effect_time > 1.98 && render_effect_time < 2.02);
		assert (fabs (min_render_dt - 1.0 / caps[c]) < 0.0002);
		assert (fabs (max_render_dt - 1.0 / caps[c]) < 0.0002);

		/* 3. Controller/gyro total look dt preserves 2x parity with legacy/local. */
		assert (fabs (accumulated_input_dt - realtime) < 1e-5);
		assert (fabs (send_look_dt - send_calls * host_netinterval) < 1e-5);
		assert (fabs ((accumulated_input_dt + send_look_dt) - 2.0 * realtime) < 0.03);
	}
}

static void test_late_snapshot_monotonic_cmd_timestamps (void)
{
	/* Simulate late snapshots arriving with jitter/loss: cl.time runs past
	 * mtime[0], gets clamped back by CL_ClampClientTimeToSnapshots, and
	 * outgoing cmd->servertime must never step backwards. */
	int step;
	double snap_t = 1.0;

	reset_state ();
	cl_lowlatency.value = 1.0f;
	netdiag_active = true;
	cl.time = 1.0;
	cl.oldtime = 1.0;
	cl.mtime[1] = 0.986111;
	cl.mtime[0] = 1.0;
	cl_last_render_time = 1.0;
	realtime = 1.0;
	cl_last_advance_realtime = 1.0;

	for (step = 0; step < 200; step++)
	{
		qboolean is_render = (step % 3) != 0;
		realtime += 0.004;
		host_frametime = 0.004;

		/* Introduce periodic 40 ms stall (simulated packet loss / late snapshot). */
		if (step % 25 == 0)
		{
			cl.mtime[1] = snap_t;
			snap_t += 0.040;
			cl.mtime[0] = snap_t;
		}
		else if (step % 4 == 0 && (step % 25) > 10)
		{
			cl.mtime[1] = snap_t;
			snap_t += 0.014;
			cl.mtime[0] = snap_t;
		}

		CL_ReadFromServerPackets (true, is_render);
		CL_SendCmd ();
		if (is_render)
			cl_last_render_time = cl.time;
	}

	assert (backward_cmd_stamps == 0);
	assert (starved_calls > 0);
}

static void test_uncapped_negative_maxfps_throttle (void)
{
	reset_state ();
	host_maxfps.value = -72.0f;
	cl_lowlatency.value = 0.0f;
	Host_Throttle (0.0002);
	assert (coarse_ms == 1 && precise_ns == 0);

	reset_state ();
	host_maxfps.value = -72.0f;
	cl_lowlatency.value = 1.0f;
	host_net_accumtime = host_netinterval - 0.0004;
	Host_Throttle (0.0001);
	assert (coarse_ms == 0);
	assert (precise_ns >= 299999 && precise_ns <= 300001);
}

static void test_button_edge_preservation (void)
{
	kbutton_t attack;
	memset (&attack, 0, sizeof(attack));

	attack.state = 2 | 4;
	assert (fabs (CL_KeyState (&attack, false) - 0.25f) < 1e-6);
	assert (attack.state == (2 | 4));
	assert (fabs (CL_KeyState (&attack, true) - 0.25f) < 1e-6);
	assert (attack.state == 0);
}

static void test_netfps_probe_model (void)
{
	netfps_probe_eval_t legacy_eval, wakeup_eval;
	int i;

	reset_state ();
	netfps_probe.sample_count = 1000;
	for (i = 0; i < 1000; i++)
	{
		netfps_probe.samples[i] = 0.004;
		netfps_probe.work_samples[i] = 0.0005;
	}

	netfps_probe.independent_wakeup = false;
	Host_NetfpsProbe_Evaluate (72, &legacy_eval);
	assert (fabs (legacy_eval.effective_netfps - 62.5) < 0.5);

	netfps_probe.independent_wakeup = true;
	Host_NetfpsProbe_Evaluate (72, &wakeup_eval);
	assert (fabs (wakeup_eval.effective_netfps - 72.0) < 0.25);
	assert (wakeup_eval.send_jitter < 0.0002);
	assert (wakeup_eval.max_late < 0.0006);

	for (i = 0; i < 1000; i++)
		netfps_probe.work_samples[i] = 0.004;
	Host_NetfpsProbe_Evaluate (72, &wakeup_eval);
	assert (fabs (wakeup_eval.effective_netfps - 72.0) < 0.5);
	assert (wakeup_eval.max_late > 0.001);
}

static void record_mock_ack_rtt (double wall_now, double rtt)
{
	now_clock = wall_now;
	net_time = wall_now;
	mock_sock.lastSendTime = wall_now - rtt;
	mock_sock.lastSendWallTime = wall_now - rtt;
	mock_sock.reliable_resends = 0;
	Datagram_RecordAckRTT (&mock_sock);
}

static void test_phase_lock_convergence (void)
{
	const double rtts[] = {0.0002, 0.030};
	unsigned r;

	for (r = 0; r < sizeof(rtts) / sizeof(rtts[0]); r++)
	{
		double srv_dt = 1.0 / 70.3; /* realistic slightly-drifted 72 Hz dedicated server */
		double rtt = rtts[r];
		double one_way = rtt * 0.5;
		double send_t = 0.005; /* deliberately worst-case mid-tick initial phase */
		int tick;

		reset_state ();
		cl_lowlatency.value = 2.0f;
		host_netinterval = 1.0f / 72.0f;
		record_mock_ack_rtt (0.05, rtt);

		/* Feed 12 snapshots + initial PEXT2 cmd/ack so PLL detects srv_dt and
		 * closed-loop RTT cleanly. Start at tick 10 (> 0.14 s) so wall timestamps
		 * are strictly after the signon reliable ACK at t = 0.05 s. */
		for (tick = 10; tick <= 22; tick++)
		{
			double srv_tick = tick * srv_dt;
			CL_NoteCmdSent (tick, srv_tick - one_way - 0.002);
			CL_NoteCmdAck (tick, srv_tick + one_way);
			CL_NoteServerSnapshot (srv_tick, srv_tick + one_way);
		}

		/* Simulate 40 send ticks and verify packet arrival converges right before
		 * the server tick (w2srv ~ 2.4 ms, never drifting across the tick). */
		{
			int snap_tick = 22;
			int seq = 22;
			int last_srv_seq = 22;
			double pending_arr[256];
			int pending_seq[256];
			int p_head = 0, p_tail = 0;
			send_t = 22 * srv_dt + one_way + 0.004;
			for (tick = 0; tick < 40; tick++)
			{
				double corr;
				while ((snap_tick + 1) * srv_dt + one_way <= send_t)
				{
					double srv_now;
					snap_tick++;
					srv_now = snap_tick * srv_dt;
					while (p_tail < p_head && pending_arr[p_tail & 255] <= srv_now)
					{
						last_srv_seq = pending_seq[p_tail & 255];
						p_tail++;
					}
					if (last_srv_seq > 0)
						CL_NoteCmdAck (last_srv_seq, srv_now + one_way);
					CL_NoteServerSnapshot (srv_now, srv_now + one_way);
				}
				seq++;
				CL_NoteCmdSent (seq, send_t);
				pending_arr[p_head & 255] = send_t + one_way;
				pending_seq[p_head & 255] = seq;
				p_head++;

				corr = CL_ComputeSendPhaseCorrection (send_t, host_netinterval);
				send_t += host_netinterval - corr;
			}
		}

		{
			/* Compute how far before the next server tick the packet arrives. */
			double srv_arrival = send_t + one_way;
			double k = ceil (srv_arrival / srv_dt);
			double w2srv = k * srv_dt - srv_arrival;
			assert (w2srv >= 0.0018 && w2srv <= 0.0036);
		}
	}
}

static void test_classic_rtt_expiry_and_bucket_rotation (void)
{
	double srv_dt = 1.0 / 72.0;
	int tick;

	reset_state ();
	cl_lowlatency.value = 2.0f;
	host_netinterval = 1.0f / 72.0f;

	/* Initial 10 ms ACK at t = 1.0 s. */
	record_mock_ack_rtt (1.0, 0.010);
	assert (fabs (NET_QSocketGetMinAckRTT (&mock_sock, 2.0, 30.0) - 0.010) < 1e-6);

	/* Edge case: bucket rotates at t = 30.0 s (29 s after the 10 ms sample)
	 * with a new 40 ms ACK. At t = 32.0 s, the carried 10 ms sample is 31 s
	 * old (> 30 s limit) and MUST expire immediately so 40 ms wins. */
	record_mock_ack_rtt (30.0, 0.040);
	assert (fabs (NET_QSocketGetMinAckRTT (&mock_sock, 30.5, 30.0) - 0.010) < 1e-6);
	assert (fabs (NET_QSocketGetMinAckRTT (&mock_sock, 32.0, 30.0) - 0.040) < 1e-6);

	/* After > 30 s with no fresh reliable ACK, RTT expires completely. */
	assert (NET_QSocketGetMinAckRTT (&mock_sock, 61.0, 30.0) == 0.0);

	/* Classic NQ (no PEXT2 move acks) must NEVER phase-steer, even at
	 * cl_lowlatency = 2 with a fresh reliable ACK RTT, because classic NQ
	 * cannot observe busy-server T_work between SV_RunClients and snapshots. */
	record_mock_ack_rtt (65.0, 0.030);
	assert (fabs (NET_QSocketGetMinAckRTT (&mock_sock, 65.5, 30.0) - 0.030) < 1e-6);
	for (tick = 0; tick < 12; tick++)
		CL_NoteServerSnapshot (65.0 + tick * srv_dt, 65.0 + tick * srv_dt + 0.015);
	assert (CL_ComputeSendPhaseCorrection (65.0 + 11 * srv_dt + 0.020, host_netinterval) == 0.0);
}

static void test_pext2_busy_server_twork (void)
{
	/* Busy server model: SV_RunClients reads input at T_read = tick * srv_dt,
	 * runs SV_Physics for T_work = 4.0 ms, then sends snapshot at T_read + T_work.
	 * Verify cl_lowlatency=1 does not steer, while cl_lowlatency=2 + PEXT2
	 * closed-loop acks absorb T_work and land moves BEFORE T_read (not cliff-locked). */
	double srv_dt = 1.0 / 72.0;
	double rtt = 0.030;
	double one_way = rtt * 0.5;
	double t_work = 0.004;
	double send_t = 0.200;
	int snap_tick = 0;
	int seq = 0;
	int last_srv_seq = 0;
	double pending_arr[512];
	int pending_seq[512];
	int p_head = 0, p_tail = 0;
	double w2read_sum = 0.0;
	int w2read_n = 0;
	int step;

	reset_state ();
	cl_lowlatency.value = 1.0f;
	host_netinterval = 1.0f / 72.0f;
	record_mock_ack_rtt (0.05, rtt);

	/* Warm snapshots + acks and confirm cl_lowlatency = 1 keeps steering off. */
	for (step = 1; step <= 12; step++)
	{
		double t_read = step * srv_dt;
		double t_snap_recv = t_read + t_work + one_way;
		CL_NoteCmdSent (step, t_read - one_way - 0.002);
		CL_NoteCmdAck (step, t_snap_recv);
		CL_NoteServerSnapshot (t_read, t_snap_recv);
	}
	assert (CL_ComputeSendPhaseCorrection (12 * srv_dt + t_work + one_way + 0.003, host_netinterval) == 0.0);

	/* Now test cl_lowlatency = 2 on the busy server (T_work = 4.0 ms). */
	reset_state ();
	cl_lowlatency.value = 2.0f;
	host_netinterval = 1.0f / 72.0f;
	record_mock_ack_rtt (0.05, rtt);

	for (step = 0; step < 120; step++)
	{
		double corr;
		while ((snap_tick + 1) * srv_dt + t_work + one_way <= send_t)
		{
			double t_read, t_snap_recv;
			snap_tick++;
			t_read = snap_tick * srv_dt;
			t_snap_recv = t_read + t_work + one_way;
			/* Server only sees moves that arrived by T_read (before T_work!). */
			while (p_tail < p_head && pending_arr[p_tail & 511] <= t_read)
			{
				last_srv_seq = pending_seq[p_tail & 511];
				p_tail++;
			}
			if (last_srv_seq > 0)
				CL_NoteCmdAck (last_srv_seq, t_snap_recv);
			CL_NoteServerSnapshot (t_read, t_snap_recv);
		}

		seq++;
		CL_NoteCmdSent (seq, send_t);
		pending_arr[p_head & 511] = send_t + one_way;
		pending_seq[p_head & 511] = seq;
		p_head++;

		if (step >= 70)
		{
			double arr = send_t + one_way;
			double next_read = ceil (arr / srv_dt) * srv_dt;
			w2read_sum += (next_read - arr);
			w2read_n++;
		}

		corr = CL_ComputeSendPhaseCorrection (send_t, host_netinterval);
		send_t += host_netinterval - corr;
	}

	{
		double avg_w2read = w2read_sum / w2read_n;
		assert (avg_w2read >= 0.0005 && avg_w2read <= 0.0055);
	}
}

static void test_pext2_midgame_rtt_drift (void)
{
	/* Simulate real PEXT2 loop where true RTT walks across every cliff edge:
	 * 30 -> 32 -> 33 -> 34 -> 36 -> 45 -> 30 ms. Verify the PLL recovers from
	 * every shift instead of getting cliff-locked at ~12-13 ms w2srv. */
	const double stages[] = {0.030, 0.032, 0.033, 0.034, 0.036, 0.045, 0.030};
	double srv_dt = 1.0 / 72.0;
	double send_t = 0.200;
	int snap_tick = 0;
	int seq = 0;
	int last_srv_seq = 0;
	double pending_arr[512];
	int pending_seq[512];
	int p_head = 0, p_tail = 0;
	unsigned s;

	reset_state ();
	cl_lowlatency.value = 2.0f;
	host_netinterval = 1.0f / 72.0f;
	record_mock_ack_rtt (0.05, stages[0]);

	for (s = 0; s < sizeof(stages) / sizeof(stages[0]); s++)
	{
		double rtt = stages[s];
		double one_way = rtt * 0.5;
		double w2srv_sum = 0.0;
		int w2srv_n = 0;
		int step;

		for (step = 0; step < 300; step++)
		{
			double corr;
			/* Deliver all server snapshots that have arrived at client by send_t. */
			while ((snap_tick + 1) * srv_dt + one_way <= send_t)
			{
				double srv_now;
				snap_tick++;
				srv_now = snap_tick * srv_dt;
				while (p_tail < p_head && pending_arr[p_tail & 511] <= srv_now)
				{
					last_srv_seq = pending_seq[p_tail & 511];
					p_tail++;
				}
				if (last_srv_seq > 0)
					CL_NoteCmdAck (last_srv_seq, srv_now + one_way);
				CL_NoteServerSnapshot (srv_now, srv_now + one_way);
			}

			seq++;
			CL_NoteCmdSent (seq, send_t);
			pending_arr[p_head & 511] = send_t + one_way;
			pending_seq[p_head & 511] = seq;
			p_head++;

			if (step >= 200)	/* sweeps are at least 2 s apart */
			{
				double arr = send_t + one_way;
				double next_srv = ceil (arr / srv_dt) * srv_dt;
				w2srv_sum += (next_srv - arr);
				w2srv_n++;
			}

			corr = CL_ComputeSendPhaseCorrection (send_t, host_netinterval);
			send_t += host_netinterval - corr;
		}

		/* After settling at each RTT stage (30 -> 33 -> 45 -> 30 ms), average
		 * server buffer wait must stay low (~2-4 ms), never cliff-locked at ~13 ms! */
		{
			double avg_w2srv = w2srv_sum / w2srv_n;
			if (!(avg_w2srv >= 0.00005 && avg_w2srv <= 0.0055))
				fprintf (stderr, "midgame_rtt_drift fail: stage=%u rtt=%.4f avg_w2srv=%.4f pext_est_rtt=%.4f locked=%d\n",
					s, rtt, avg_w2srv, cl_phase.pext_est_rtt, cl_phase.phase_locked);
			assert (avg_w2srv >= 0.00005 && avg_w2srv <= 0.0055);
		}
	}
}

static uint32_t rng_state = 0x12345678u;
static double rand_uniform01 (void)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return (double)(rng_state >> 8) / 16777216.0;
}

static double rand_exp (double mean)
{
	double u = rand_uniform01 ();
	if (u < 1e-6)
		u = 1e-6;
	return -mean * log (u);
}

static void test_jitter_sweep_no_regression (void)
{
	/* Mirror an adversarial jitter sweep: exponential random delay each way
	 * with mean 0.5, 1.0, 1.5, 2.0 ms across all 8 starting phases. Verify
	 * steered skipped-tick rate improves at low jitter and stays bounded at
	 * high jitter (auto-disengaging instead of blowing up to 12-19%). */
	const double avg_delays[] = {0.0005, 0.0010, 0.0015, 0.0020};
	double srv_dt = 1.0 / 72.0;
	unsigned d;

	for (d = 0; d < sizeof(avg_delays) / sizeof(avg_delays[0]); d++)
	{
		double avg_j = avg_delays[d];
		int mode;
		int skips[2] = {0, 0};
		int total_ticks = 0;

		for (mode = 0; mode < 2; mode++)
		{
			int phase_idx;
			for (phase_idx = 0; phase_idx < 8; phase_idx++)
			{
				double base_rtt = 0.030;
				double send_t = 0.200 + (phase_idx / 8.0) * srv_dt;
				int snap_tick = 0;
				int seq = 0;
				int last_srv_seq = 0;
				int moves_in_tick = 0;
				double pending_arr[1024];
				int pending_seq[1024];
				int p_head = 0, p_tail = 0;
				int step;

				rng_state = 0x9e3779b9u + d * 101u + (uint32_t)phase_idx * 17u;
				reset_state ();
				cl_lowlatency.value = mode ? 2.0f : 0.0f;
				host_netinterval = 1.0f / 72.0f;
				record_mock_ack_rtt (0.05, base_rtt);

				for (step = 0; step < 500; step++)
				{
					double up_delay = base_rtt * 0.5 + rand_exp (avg_j);
					double corr;

					while (1)
					{
						double srv_now = (snap_tick + 1) * srv_dt;
						double dn_delay = base_rtt * 0.5 + rand_exp (avg_j);
						if (srv_now + dn_delay > send_t)
							break;
						snap_tick++;
						moves_in_tick = 0;
						while (p_tail < p_head && pending_arr[p_tail & 1023] <= srv_now)
						{
							last_srv_seq = pending_seq[p_tail & 1023];
							p_tail++;
							moves_in_tick++;
						}
						if (snap_tick > 60)
						{
							if (mode == 0)
								total_ticks++;
							if (moves_in_tick == 0)
								skips[mode]++;
						}
						if (last_srv_seq > 0)
							CL_NoteCmdAck (last_srv_seq, srv_now + dn_delay);
						CL_NoteServerSnapshot (srv_now, srv_now + dn_delay);
					}

					seq++;
					CL_NoteCmdSent (seq, send_t);
					pending_arr[p_head & 1023] = send_t + up_delay;
					pending_seq[p_head & 1023] = seq;
					p_head++;

					corr = CL_ComputeSendPhaseCorrection (send_t, host_netinterval);
					send_t += host_netinterval - corr;
				}
			}
		}

		{
			double unsteered_pct = 100.0 * skips[0] / (double)total_ticks;
			double steered_pct = 100.0 * skips[1] / (double)total_ticks;
			assert (steered_pct <= unsteered_pct + 0.5);
		}
	}
}

/* Event-driven client <-> server link for cl_lowlatency 2. Every delay is drawn
 * separately per direction, so upload trouble is invisible in the snapshots. */
typedef struct
{
	double	srv_hz, net_hz;
	double	rtt, rtt_after, rtt_change_at;	/* seconds; change at sim time, 0 for never */
	double	client_jitter;	/* sends go out up to this late */
	double	read_jitter;	/* snapshots are parsed up to this late */
	double	up_chance, up_delay;	/* chance of a delayed move, and the delay */
	double	path_jitter;	/* mean extra delay each way, exponential */
	double	gust_every;		/* double path_jitter comes and goes this often */
	double	queue_peak, queue_period;	/* upload queue filling and draining */
	double	up_loss, down_loss;
	double	hitch_every, hitch_len;
	double	t_work;
	double	seconds, settle;
	double	sv_uptime;		/* server time is sent as a float, so this costs precision */
} link_t;

typedef struct
{
	double	wait;		/* mean ms a move sits at the server before it is read */
	double	missed;		/* % of server ticks without a fresh move */
	double	locked;		/* % of sends on target */
	double	est;		/* final RTT estimate, ms */
	double	extra;		/* mean adaptive margin, ms */
	double	free_pct;	/* % of sends made while fallen back or trying it */
	int		fallbacks;
} link_result_t;

static double link_jitter (const link_t *l, double t)
{
	if (l->gust_every <= 0.0)
		return l->path_jitter;
	return fmod (t, l->gust_every) < 0.25 * l->gust_every ? 2.0 * l->path_jitter : 0.0;
}

#define LINK_RING 1024
static link_result_t run_link (const link_t *l, int mode, uint32_t seed)
{
	static double arrive[LINK_RING], snap_at[LINK_RING];
	static int snap_ack[LINK_RING];
	double interval = 1.0 / l->net_hz, srv_dt = 1.0 / l->srv_hz;
	double ideal = 0.2 + (seed % 16) / 16.0 * srv_dt, send = ideal;
	double next_hitch = l->hitch_every, last_snap_at = 0.0;
	double wait_sum = 0.0, extra_sum = 0.0;
	int seq = 0, read_seq = 0, tick = 0, shown = 0, best = 0;
	int waits = 0, ticks = 0, missed = 0, sends = 0, locked = 0, frees = 0;
	link_result_t r;

	reset_state ();
	cl_lowlatency.value = (float)mode;
	rng_state = 0x9e3779b9u ^ (seed * 2654435761u);
	while (1)
	{
		double tick_at = 0.1 + tick * srv_dt;
		double rtt = (l->rtt_change_at > 0.0 && q_min (tick_at, send) >= l->rtt_change_at) ? l->rtt_after : l->rtt;
		double seen_at = (shown < tick) ? snap_at[shown % LINK_RING] : 1e9;

		if (tick_at >= l->seconds)
			break;
		if (tick_at <= send && tick_at <= seen_at)
		{
			int fresh = 0, i;
			for (i = read_seq + 1; i <= seq && i <= read_seq + 64; i++)
				if (arrive[i % LINK_RING] <= tick_at)
				{
					fresh = i;
					if (tick_at > l->settle)
					{
						wait_sum += tick_at - arrive[i % LINK_RING];
						waits++;
					}
				}
			if (fresh)
				best = read_seq = fresh;
			if (tick_at > l->settle)
			{
				ticks++;
				missed += !fresh;
			}
			snap_ack[tick % LINK_RING] = rand_uniform01 () < l->down_loss ? -1 : best;
			last_snap_at = q_max (last_snap_at, tick_at + l->t_work + rtt * 0.5 + rand_uniform01 () * l->read_jitter + rand_exp (link_jitter (l, tick_at)));
			snap_at[tick % LINK_RING] = last_snap_at;
			tick++;
		}
		else if (seen_at <= send)
		{
			int ack = snap_ack[shown % LINK_RING];
			if (ack >= 0)
			{
				if (ack > 0)
					CL_NoteCmdAck (ack, seen_at);
				CL_NoteServerSnapshot ((float)(l->sv_uptime + 0.1 + shown * srv_dt), seen_at);
			}
			shown++;
		}
		else
		{
			double delay = rtt * 0.5 + rand_exp (link_jitter (l, send)), corr;

			if (l->queue_peak > 0.0)
				delay += l->queue_peak * fabs (2.0 * fmod (send / l->queue_period, 1.0) - 1.0);
			seq++;
			if (rand_uniform01 () < l->up_chance)
				delay += l->up_delay;
			arrive[seq % LINK_RING] = rand_uniform01 () < l->up_loss ? 1e9 : send + delay;
			CL_NoteCmdSent (seq, send);
			corr = CL_ComputeSendPhaseCorrection (send, interval);
			if (send > l->settle)
			{
				sends++;
				locked += cl_phase.phase_locked;
				extra_sum += cl_phase.extra_margin;
				frees += (cl_phase.status == PHASE_OFF_FALLBACK);
			}
			ideal += interval - corr;
			if (l->hitch_every > 0.0 && ideal >= next_hitch)
			{
				ideal += l->hitch_len;
				next_hitch += l->hitch_every;
			}
			send = ideal + rand_uniform01 () * l->client_jitter;
		}
	}
	r.wait = 1000.0 * wait_sum / waits;
	r.missed = 100.0 * missed / ticks;
	r.locked = 100.0 * locked / sends;
	r.est = 1000.0 * cl_phase.pext_est_rtt;
	r.extra = 1000.0 * extra_sum / sends;
	r.free_pct = 100.0 * frees / sends;
	r.fallbacks = cl_phase.total_fallbacks;
	return r;
}

/* Mean over starting phases. */
static link_result_t average_link (const link_t *l, int mode, int runs)
{
	link_result_t sum;
	int i;

	memset (&sum, 0, sizeof (sum));
	for (i = 0; i < runs; i++)
	{
		link_result_t r = run_link (l, mode, (uint32_t)i * 5 + 1);
		sum.wait += r.wait / runs;
		sum.missed += r.missed / runs;
		sum.locked += r.locked / runs;
		sum.est += r.est / runs;
		sum.extra += r.extra / runs;
		sum.free_pct += r.free_pct / runs;
		sum.fallbacks += r.fallbacks;
	}
	return sum;
}

static link_t steady_link (void)
{
	/* A real link is never perfectly steady, and the RTT estimate used to drift
	 * upward on exactly this much scheduling noise. */
	link_t l;
	memset (&l, 0, sizeof (l));
	l.srv_hz = 70.3;
	l.net_hz = 72.0;
	l.rtt = 0.030;
	l.client_jitter = 0.0007;
	l.read_jitter = 0.0007;
	l.seconds = 60.0;
	l.settle = 10.0;
	return l;
}

static void check_link (const char *what, int ok, const link_result_t *free_run, const link_result_t *steered)
{
	if (ok)
		return;
	fprintf (stderr, "%s: mode 1 wait %.2f ms missed %.2f%%, mode 2 wait %.2f ms missed %.2f%% "
		"locked %.0f%% est %.2f ms extra %.2f ms free %.0f%% fallbacks %d\n", what,
		free_run->wait, free_run->missed, steered->wait, steered->missed, steered->locked,
		steered->est, steered->extra, steered->free_pct, steered->fallbacks);
	abort ();
}

static void test_link_rtt_estimate_does_not_drift (void)
{
	const double rtts[] = {0.0002, 0.030, 0.080};
	unsigned i;

	for (i = 0; i < sizeof (rtts) / sizeof (rtts[0]); i++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.rtt = rtts[i];
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("steady link", b.wait < a.wait - 2.5 && b.missed < 0.05 &&
			b.est > l.rtt * 1000.0 - 0.1 && b.est < l.rtt * 1000.0 + 1.5 && b.locked > 90.0, &a, &b);
	}
}

static void test_link_long_map_uptime (void)
{
	/* Dedicated servers can sit on one map all day. */
	const double hours[] = {2.0, 5.0, 10.0, 20.0};
	unsigned i;

	for (i = 0; i < sizeof (hours) / sizeof (hours[0]); i++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.sv_uptime = hours[i] * 3600.0;
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("long map uptime", b.wait < a.wait - 1.5 && b.missed < 0.1 && b.locked > 80.0, &a, &b);
	}
}

static void test_mode_change_starts_over (void)
{
	link_t l = steady_link ();

	(void)run_link (&l, 2, 3);
	cl_phase.arm = PHASE_ARM_HOLD_FREE;
	cl_phase.hold_until = 1e9;
	CL_LowLatency_f (&cl_lowlatency);
	assert (cl_phase.arm == PHASE_ARM_ADAPT && cl_phase.pext_est_rtt == 0.0 && cl_phase.stable_snaps == 0);
}

static void test_link_rtt_changes (void)
{
	/* Small drops are the hard ones: a locked sender sees no sign of them. */
	const double after[] = {0.022, 0.024, 0.026, 0.028, 0.031, 0.033, 0.035, 0.045};
	unsigned i;

	for (i = 0; i < sizeof (after) / sizeof (after[0]); i++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.rtt_after = after[i];
		l.rtt_change_at = 12.0;
		l.settle = 12.0 + CL_PHASE_SWEEP_PERIOD + 2.0;
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("rtt change", b.wait < a.wait - 2.0 && b.missed < 0.1 &&
			b.est < after[i] * 1000.0 + 1.5, &a, &b);
	}
}

static void test_link_uplink_jitter (void)
{
	/* The snapshots look perfect, only upstream moves are delayed. */
	unsigned ms;

	for (ms = 2; ms <= 6; ms++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.up_chance = 0.10;
		l.up_delay = ms * 0.001;
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("uplink jitter", b.missed < a.missed - 0.5 && b.wait < a.wait - 0.5, &a, &b);
		if (ms >= 5)
			check_link ("uplink jitter margin", b.extra > 1.0, &a, &b);
	}
}

static void test_link_gusty_jitter (void)
{
	/* Snapshot jitter that comes and goes must not wipe out the margin learned
	 * for late moves, which keep coming. */
	link_t l = steady_link ();
	link_result_t a, b;

	l.up_chance = 0.10;
	l.up_delay = 0.005;
	l.path_jitter = 0.0005;
	l.gust_every = 4.0;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("gusty jitter", b.missed < 0.7 * a.missed && b.wait < a.wait - 0.8 && b.extra > 2.0, &a, &b);
}

static void test_link_two_way_jitter (void)
{
	const double means[] = {0.0003, 0.0005, 0.00075, 0.0010};
	unsigned i;

	for (i = 0; i < sizeof (means) / sizeof (means[0]); i++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.path_jitter = means[i];
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("two-way jitter", b.missed < a.missed && b.wait < a.wait - 1.5 && b.locked > 50.0, &a, &b);
	}
}

static void test_link_loss_and_hitches (void)
{
	/* Margin can't save a lost packet or a stalled client, so neither may cost
	 * the head start or push mode 2 off. */
	link_t l = steady_link ();
	link_result_t a, b;

	l.up_loss = l.down_loss = 0.01;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("1% loss", b.missed < a.missed + 0.3 && b.wait < a.wait - 1.5, &a, &b);

	l.up_loss = l.down_loss = 0.02;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("2% loss", b.missed < a.missed + 0.4 && b.wait < a.wait - 1.5, &a, &b);

	l = steady_link ();
	l.down_loss = 0.03;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("download loss", b.missed < 0.05 && b.locked > 90.0, &a, &b);

	l = steady_link ();
	l.hitch_every = 1.0;
	l.hitch_len = 0.030;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("client hitches", b.extra < 0.1 && b.wait < a.wait - 2.5 && !b.fallbacks, &a, &b);
}

static void test_link_fallback (void)
{
	/* Delays no margin can absorb: steering ends up missing more ticks than it
	 * is worth, so it has to let go, and keep delivery close to mode 1. */
	link_t l = steady_link ();
	link_result_t a, b;

	l.up_chance = 0.10;
	l.up_delay = 0.008;
	l.seconds = 120.0;
	l.settle = 30.0;
	a = average_link (&l, 1, 8);
	b = average_link (&l, 2, 8);
	check_link ("fallback", b.fallbacks > 0 && b.free_pct > 40.0 && b.missed < a.missed + 2.0, &a, &b);

	/* ... and comes back once the link recovers. */
	l = steady_link ();
	(void)run_link (&l, 2, 3);
	cl_phase.arm = PHASE_ARM_HOLD_FREE;
	cl_phase.hold_until = cl_phase.last_snap_wall + 5.0;
	cl_phase.arm_wall = 0.0;
	assert (CL_ComputeSendPhaseCorrection (cl_phase.last_snap_wall + 0.001, host_netinterval) > 0.0);	/* releases to mid-tick */
	assert (cl_phase.status == PHASE_OFF_FALLBACK && !cl_phase.phase_locked);
	cl_phase.hold_until = cl_phase.last_snap_wall;
	CL_PhaseScoreTick (false, cl_phase.last_snap_wall + 0.001);
	assert (cl_phase.arm == PHASE_ARM_ADAPT);
}

static void test_link_double_rate (void)
{
	const double delays[] = {0.0, 0.003, 0.005};
	unsigned i;

	for (i = 0; i < sizeof (delays) / sizeof (delays[0]); i++)
	{
		link_t l = steady_link ();
		link_result_t a, b;
		l.net_hz = 144.0;
		l.up_chance = delays[i] > 0.0 ? 0.10 : 0.0;
		l.up_delay = delays[i];
		a = average_link (&l, 1, 8);
		b = average_link (&l, 2, 8);
		check_link ("double rate", b.wait < a.wait - 0.2 && b.missed < 0.05 && b.extra < 0.2, &a, &b);
	}
}

static void test_jitter_hysteresis (void)
{
	/* Jitter hovering around the limit must stop steering once, not toggle it. */
	link_t l = steady_link ();
	int i, flips = 0;
	double wall, sv;

	l.seconds = 5.0;
	(void)run_link (&l, 2, 1);
	assert (!cl_phase.jitter_veto);
	wall = cl_phase.last_snap_wall;
	sv = cl_phase.last_snap_svtime;
	for (i = 0; i < 400; i++)
	{
		qboolean was = cl_phase.jitter_veto;
		double dt = 1.0 / 70.3;
		sv += dt;
		wall += dt;
		cl_phase.snap_jitter = CL_PHASE_JITTER_OFF + ((i / 8 & 1) ? 0.0004 : -0.0004);
		CL_NoteServerSnapshot (sv, wall);
		flips += was != cl_phase.jitter_veto;
	}
	assert (flips == 1);
	assert (cl_phase.jitter_veto);
	for (i = 0; i < 400; i++)
	{
		sv += 1.0 / 70.3;
		wall += 1.0 / 70.3;
		CL_NoteServerSnapshot (sv, wall);
	}
	assert (!cl_phase.jitter_veto);
}

static void test_negative_accum_disable_isolation_no_stall (void)
{
	double srv_dt = 1.0 / 72.0;
	int tick;

	reset_state ();
	cl_lowlatency.value = 2.0f;
	host_maxfps.value = 250.0f;
	Max_Fps_f (&host_maxfps);
	assert (host_netinterval > 0.0f);

	/* Establish phase lock with a known PEXT2 RTT, then fire a send slightly earlier
	 * than target_phase so CL_ComputeSendPhaseCorrection returns a negative
	 * correction and drives host_net_accumtime below zero. */
	record_mock_ack_rtt (0.05, 0.030);
	for (tick = 0; tick < 16; tick++)
	{
		double srv_t = 1.0 + tick * srv_dt;
		CL_NoteCmdSent (tick + 1, srv_t - 0.017);
		CL_NoteCmdAck (tick + 1, srv_t + 0.015);
		CL_NoteServerSnapshot (srv_t, srv_t + 0.015);
	}

	cl_phase.sweep_next_wall = 1e9;	/* already calibrated */
	host_net_accumtime = 0.0;
	now_clock = cl_phase.last_snap_wall + 0.002;
	Host_ApplySendPhaseCorrection (1.0 / 250.0);
	assert (host_net_accumtime < 0.0);

	/* Lowering host_maxfps to <= 72 disables renderer/network isolation
	 * (host_netinterval = 0). The accumulator must reset to 0 so
	 * (host_net_accumtime >= host_netinterval) does not permanently stall. */
	host_maxfps.value = 72.0f;
	Max_Fps_f (&host_maxfps);
	assert (host_netinterval == 0.0f);
	assert (host_net_accumtime == 0.0);
	assert (host_net_accumtime >= host_netinterval);
}

static void test_idrive_same_frame_opposite_keys (void)
{
	usercmd_t cmd;

	reset_state ();
	memset (&in_strafe, 0, sizeof (in_strafe));
	memset (&in_right, 0, sizeof (in_right));
	memset (&in_left, 0, sizeof (in_left));
	memset (&in_moveright, 0, sizeof (in_moveright));
	memset (&in_moveleft, 0, sizeof (in_moveleft));
	memset (&in_up, 0, sizeof (in_up));
	memset (&in_down, 0, sizeof (in_down));
	memset (&in_klook, 0, sizeof (in_klook));
	memset (&in_forward, 0, sizeof (in_forward));
	memset (&in_back, 0, sizeof (in_back));
	memset (&in_speed, 0, sizeof (in_speed));

	/* Both opposite strafe keys pressed in the SAME frame (identical downtime
	 * == realtime), but moveright pressed after moveleft (downseq 2 > 1).
	 * cl_iDrive must pick moveright instead of tying and cancelling to 0. */
	cl_iDrive.value = 1.0f;
	in_moveleft.state = 1 | 2;
	in_moveleft.downtime = 5.0;
	in_moveleft.downseq = 1;
	in_moveright.state = 1 | 2;
	in_moveright.downtime = 5.0;
	in_moveright.downseq = 2;

	CL_BaseMove (&cmd, false);
	assert (cmd.sidemove > 0.0f);

	/* Reverse order: moveleft pressed after moveright in same frame wins left. */
	in_moveleft.downseq = 3;
	CL_BaseMove (&cmd, false);
	assert (cmd.sidemove < 0.0f);
}

/* The dedicated loop has already waited sys_ticrate: no wakeup may be skipped,
   whatever host_maxfps says, or rates above 72 Hz run at half speed. */
static void test_dedicated_ticrate (void)
{
	const float rates[] = {0.01f, 0.0125f, 0.0138f, 0.05f, 0.15f};
	const float caps[] = {250.0f, 72.0f, 30.0f, 0.0f, -72.0f};
	unsigned r, c;
	int i;

	for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
		for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
		{
			reset_state ();
			isDedicated = true;
			host_netinterval = 0.0f;
			sys_ticrate.value = rates[r];
			host_maxfps.value = caps[c];
			Max_Fps_f (&host_maxfps);
			assert (host_netinterval == 0.0f);
			for (i = 0; i < 100; i++)
			{
				assert (Host_FilterTime (rates[r]));
				assert (fabs (host_frametime - rates[r]) < 1e-9);
			}
			/* a stall still advances the game by a bounded step */
			assert (Host_FilterTime (3.0) && host_frametime == 0.2);
		}

	/* sys_ticrate 0 never waits, so the filter has to hold it to 72 Hz */
	reset_state ();
	isDedicated = true;
	sys_ticrate.value = 0.0f;
	assert (!Host_FilterTime (0.001));
	assert (Host_FilterTime (0.013));
	sys_ticrate.value = 0.05f;
	isDedicated = false;
}

static void test_synthetic_lag_throttle_and_phase (void)
{
	/* Capped FPS: wake on the exact next queued move deadline, not a 1 ms poll. */
	reset_state ();
	host_maxfps.value = 60.0f;
	now_clock = 1.000;
	mock_next_lag_time = 1.0045;
	Host_Throttle (0.0002);
	assert (coarse_ms == 0);
	assert (precise_ns >= 4499999 && precise_ns <= 4500001);

	/* Already-due queued move skips sleeping completely. */
	reset_state ();
	host_maxfps.value = 60.0f;
	now_clock = 1.005;
	mock_next_lag_time = 1.004;
	Host_Throttle (0.0002);
	assert (coarse_ms == 0 && precise_ns == 0);

	/* Uncapped client with a move due in < 1 ms sleeps only to the deadline. */
	reset_state ();
	host_maxfps.value = -72.0f;
	now_clock = 1.000;
	mock_next_lag_time = 1.0004;
	Host_Throttle (0.0001);
	assert (coarse_ms == 0);
	assert (precise_ns >= 399999 && precise_ns <= 400001);

	/* cl_lowlatency 2 disables steering only when artificial delay or queued moves exist. */
	reset_state ();
	cl_lowlatency.value = 2.0f;
	cl_phase.stable_snaps = 16;
	cl_phase.srv_interval = 1.0 / 72.0;
	cl_phase.last_snap_wall = 1.0;
	cl_phase.pext_est_rtt = 0.020;
	cl_phase.pext_est_wall = 1.0;
	mock_lag_delay = 0.020;
	CL_ComputeSendPhaseCorrection (1.005, 1.0 / 72.0);
	assert (cl_phase.status == PHASE_OFF_LAG);

	mock_lag_delay = 0.0;
	mock_has_queued_lag = true;
	CL_ComputeSendPhaseCorrection (1.005, 1.0 / 72.0);
	assert (cl_phase.status == PHASE_OFF_LAG);

	mock_has_queued_lag = false;
	CL_ComputeSendPhaseCorrection (1.005, 1.0 / 72.0);
	assert (cl_phase.status != PHASE_OFF_LAG);
}

int main (void)
{
	test_dedicated_ticrate ();
	test_guardrails ();
	test_wakeup_wait_effects_and_controller_parity ();
	test_late_snapshot_monotonic_cmd_timestamps ();
	test_uncapped_negative_maxfps_throttle ();
	test_synthetic_lag_throttle_and_phase ();
	test_button_edge_preservation ();
	test_idrive_same_frame_opposite_keys ();
	test_netfps_probe_model ();
	test_phase_lock_convergence ();
	test_classic_rtt_expiry_and_bucket_rotation ();
	test_pext2_busy_server_twork ();
	test_pext2_midgame_rtt_drift ();
	test_jitter_sweep_no_regression ();
	test_negative_accum_disable_isolation_no_stall ();
	test_link_rtt_estimate_does_not_drift ();
	test_link_long_map_uptime ();
	test_mode_change_starts_over ();
	test_link_rtt_changes ();
	test_link_uplink_jitter ();
	test_link_gusty_jitter ();
	test_link_two_way_jitter ();
	test_link_loss_and_hitches ();
	test_link_fallback ();
	test_link_double_rate ();
	test_jitter_hysteresis ();
	puts ("net_scheduler: all checks passed");
	return 0;
}
'''


# The Unix wait against a real socket: early wakeup for a packet, no oversleep
# without one, and no descriptor mix-ups. Not built on Windows.
unix_wait = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#ifdef __sun
#include <sys/filio.h>
#endif
typedef int qboolean;
#define INVALID_SOCKET (-1)
#define SYS_WAIT_TIMEOUT 0
#define SYS_WAIT_EVENT 1
#define q_min(a,b) ((a) < (b) ? (a) : (b))
typedef struct { int disconnected, isvirtual, socket, driver; } qsocket_t;
static struct { const char *name; } net_drivers[] = {{"Loopback"}, {"Datagram"}, {"ICE"}};
static const int net_numdrivers = 3;
static double Sys_DoubleTime (void)
{
	struct timespec t;
	clock_gettime (CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}
''' + "\n".join([
    extract_function(sys_unix_src, "int Sys_WaitForInputOrEvent (double timeout_seconds, void *wait_handle)"),
    extract_function(net_main_src, "static qboolean NET_QSocketHasUDPSocket(const qsocket_t *s)"),
    extract_function(net_main_src, "void *NET_QSocketGetReadEvent(const qsocket_t *s)"),
    extract_function(net_main_src, "qboolean NET_QSocketHasPendingRead(const qsocket_t *s)"),
]) + r'''
int main (void)
{
	qsocket_t s = {0, 0, 0, 1}, ice = {0, 0, 0, 2};
	double start, over = 1.0;
	int fds[2], i;

	assert (!NET_QSocketGetReadEvent (NULL) && !NET_QSocketGetReadEvent (&ice));
	assert (Sys_WaitForInputOrEvent (0.01, NULL) == -1);
	assert (socketpair (AF_UNIX, SOCK_DGRAM, 0, fds) == 0);
	s.socket = fds[0];
	assert (!NET_QSocketHasPendingRead (&s));

	/* Best of several: a loaded machine can delay any one wakeup. */
	for (i = 0; i < 20; i++)
	{
		start = Sys_DoubleTime ();
		assert (Sys_WaitForInputOrEvent (0.006, NET_QSocketGetReadEvent (&s)) == SYS_WAIT_TIMEOUT);
		over = q_min (over, Sys_DoubleTime () - start - 0.006);
	}
	assert (over > -0.0005 && over < 0.0005);

	assert (send (fds[1], "x", 1, 0) == 1);
	assert (NET_QSocketHasPendingRead (&s));
	assert (Sys_WaitForInputOrEvent (5.0, NET_QSocketGetReadEvent (&s)) == SYS_WAIT_EVENT);
	s.disconnected = 1;
	assert (!NET_QSocketGetReadEvent (&s) && !NET_QSocketHasPendingRead (&s));
	puts ("net_scheduler: unix socket wait passed");
	return 0;
}
'''


def main():
    cc = os.environ.get("CC", "gcc" if os.name == "nt" else "cc")
    with tempfile.TemporaryDirectory(prefix="qssm-net-scheduler-") as tmp:
        src = Path(tmp) / "test.c"
        exe = Path(tmp) / ("test.exe" if os.name == "nt" else "test")
        src.write_text(harness_prefix + production + tests, encoding="utf-8")
        subprocess.run(
            [cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", str(src), "-lm", "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)
        if os.name != "nt":
            src.write_text(unix_wait, encoding="utf-8")
            subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
