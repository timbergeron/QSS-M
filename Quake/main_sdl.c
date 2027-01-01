/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2005 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include "quakedef.h"
#include "update.h"
#include "quake_data_import.h"
#include <SDL3/SDL.h>
#if defined(__APPLE__)
// The Cocoa launcher owns main() and enters QSSM_Main itself.
#define SDL_MAIN_HANDLED
#endif
// On Windows this renames main() to SDL_main and supplies the WinMain entry point.
#include <SDL3/SDL_main.h>
#include <stdio.h>

void Host_Reconnect_Con_f (void);

static Uint64 lastTime = 0; // woods #idle

static void Sys_AtExit (void)
{
	SDL_Quit();
}

static void Sys_InitSDL (void)
{
	const int sdl_version = SDL_GetVersion();

	Sys_Printf("Found SDL version %i.%i.%i\n", SDL_VERSIONNUM_MAJOR(sdl_version),
		SDL_VERSIONNUM_MINOR(sdl_version), SDL_VERSIONNUM_MICRO(sdl_version));

#if defined(__APPLE__)
	// The Cocoa launcher enters QSSM_Main directly instead of through SDL_main.
	SDL_SetMainReady();
#endif

	// Must precede SDL_Init; used for audio mixer names and desktop window grouping.
	// The identifier matches the macOS bundle id (Shared.xcconfig).
	SDL_SetAppMetadata("QSS-M", QSSM_VER_STRING, "com.quakeone.qssm");
	SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_TYPE_STRING, "game");

	if (!SDL_Init(0)) {
		Sys_Error("Couldn't init SDL: %s", SDL_GetError());
	}
	atexit(Sys_AtExit);
}

#define DEFAULT_MEMORY (384 * 1024 * 1024) // ericw -- was 72MB (64-bit) / 64MB (32-bit)

static quakeparms_t	parms;

// The engine entry point. macOS enters it from the Cocoa launcher (SDLMain.m
// and AppController.m); other platforms enter it from main() below.
int QSSM_Main(int argc, char *argv[])
{
	int		t;
	double		time, oldtime, newtime;

	if (QuakeDataImport_IsSelfTestArg(argc, argv))
		return QuakeDataImport_RunSelfTests();
	if (argc >= 2 && M_Update_IsSelfTestArg(argv[1]))
		return 0;
	if (argc >= 2 && M_Update_IsHelperArg(argv[1]))
		return M_UpdateHelperMain(argc, argv);

	host_parms = &parms;
	parms.basedir = ".";

	parms.argc = argc;
	parms.argv = argv;

	parms.errstate = 0;

	COM_InitArgv(parms.argc, parms.argv);

	isDedicated = (COM_CheckParm("-dedicated") != 0);
	M_Update_RecoverAtStartup();

	Sys_InitSDL ();

	Sys_Init();

	Sys_Printf("Initializing "ENGINE_NAME_AND_VER"\n");

	parms.memsize = DEFAULT_MEMORY;
	if (COM_CheckParm("-heapsize"))
	{	//in kb
		t = COM_CheckParm("-heapsize") + 1;
		if (t < com_argc)
			parms.memsize = Memory_ParseSize (com_argv[t], 1024, INT_MAX);
	}
	else if (COM_CheckParm("-mem"))
	{	//in mb, matching vanilla's arg on dos or linux.
		t = COM_CheckParm("-mem") + 1;
		if (t < com_argc)
			parms.memsize = Memory_ParseSize (com_argv[t], 1024 * 1024, INT_MAX);
	}

	parms.membase = calloc (1, parms.memsize);

	if (!parms.membase)
		Sys_Error ("Not enough memory free; check disk space\n");

	Sys_Printf("Host_Init\n");
	Host_Init();
	M_Update_ConfirmStartup();
	M_Update_PruneStagingAtStartup();
	if (isDedicated)
		Sys_InstallDedicatedSignalHandlers ();

	oldtime = Sys_DoubleTime();
	if (isDedicated)
	{
		while (1)
		{
			if (Sys_HasDedicatedQuitRequest ())
				Sys_Quit ();

			newtime = Sys_DoubleTime ();
			time = newtime - oldtime;

			while (time < sys_ticrate.value)
			{
				if (Sys_HasDedicatedQuitRequest ())
					Sys_Quit ();

				double remaining = q_min (sys_ticrate.value - time, 0.05);
				qboolean idle = !SV_HasSpawnedClients () && !SV_HasSigningOnClients () && !NET_HasPendingReliable ();

				// Sleep most of the interval at once; leave a short precise tail
				// for scheduler slop instead of polling every millisecond throughout.
				// When no clients are connected or signing on, skip the busy-wait tail.
				// Long ticks still check shutdown between chunks of at most 50 ms.
				if (idle)
				{
					if (SV_NeedsDedicatedFastIO ())
					{
						if (NET_WaitForServerActivity (remaining))
							Host_DedicatedNetworkPump ();
					}
					else
						SDL_DelayNS ((Uint64)ceil (remaining * 1000000000.0));
				}
				else if (remaining > 0.002)
				{
					double sleep_time = remaining - 0.001;
					if (SV_NeedsDedicatedFastIO ())
					{
						if (NET_WaitForServerActivity (sleep_time))
							Host_DedicatedNetworkPump ();
					}
					else
						SDL_DelayNS ((Uint64)ceil (sleep_time * 1000000000.0));
				}
				else
					SDL_DelayPrecise ((Uint64)ceil (remaining * 1000000000.0));

				if (Sys_HasDedicatedQuitRequest ())
					Sys_Quit ();

				newtime = Sys_DoubleTime ();
				time = newtime - oldtime;
			}

			if (Sys_HasDedicatedQuitRequest ())
				Sys_Quit ();

			Host_Frame (time);
			oldtime = newtime;
		}
	}
	else
	while (1)
	{
		/* Unfocused, minimised, covered, paused and idle frames are capped by
		   cl_idlefps inside Host_FrameInterval (#idlefps); minimised or fully
		   covered windows also skip drawing, since nothing would be seen. */
		scr_skipupdate = (!listening && (VID_IsMinimized() || VID_IsOccluded())) ? 1 : 0; // woods #listens #idlefps

		CL_IdleDisconnect_Frame (); // #idledisconnect

		if (cl_idle.value > 0 && cls.state == ca_disconnected && !CL_IdleDisconnectPending ()) // woods #idle #idledisconnect
		{
			Uint64 currentTime = SDL_GetTicks();
			int clampedValue = CLAMP(1, cl_idle.value, 60); // don't spam servers
			Uint32 idleInterval = 60000 * clampedValue; // 60000 ms = 1 minute

			if (lastTime == 0) // first reconnect attempt after disconnection
			{
				Con_Printf("\nattempting reconnect... will retry every ^m%d^m %s if this fails\n\n",
					clampedValue, (clampedValue == 1) ? "minute" : "minutes");
				Cbuf_AddText("reconnect\n");
				lastTime = currentTime;
			}
			else if ((currentTime - lastTime) >= idleInterval)
			{
				Con_Printf("\nidle reconnect triggered after ^m%d^m %s\n\n",
					clampedValue, (clampedValue == 1) ? "minute" : "minutes");
				Cbuf_AddText("reconnect\n");
				lastTime = currentTime; // update lastTime to prevent continuous reconnection attempts
			}
		}
		else
		{
			lastTime = 0; // reset lastTime when connected or idle reconnect is disabled
		}

		newtime = Sys_DoubleTime ();
		time = newtime - oldtime;

		Host_Frame (time);

		// The idle cap sleeps even with sys_throttle < 0, or it would only spin. #idlefps
		if ((time < sys_throttle.value || Host_IdleFrameInterval () > 0) && !cls.timedemo)
		{
			FRAMECAPTURE_BEGIN (FC_THROTTLE);
			Host_Throttle (Sys_DoubleTime () - newtime);
			FRAMECAPTURE_END ();
		}

		oldtime = newtime;
	}

	return 0;
}

#if !defined(__APPLE__)
int main(int argc, char *argv[])
{
	return QSSM_Main(argc, argv);
}
#endif
