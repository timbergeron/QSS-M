/*
Copyright (C) 1996-2001 Id Software, Inc.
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

#ifndef _QUAKE_SYS_H
#define _QUAKE_SYS_H

// sys.h -- non-portable functions

void Sys_Init (void);

//
// file IO
//

// returns the file size or -1 if file is not present.
// the file should be in BINARY mode for stupid OSs that care
qofs_t Sys_FileOpenRead (const char *path, int *hndl);
int Sys_FileOpenWrite (const char *path);
int Sys_FileOpenMemory (byte *memory, qofs_t length);

void Sys_FileClose (int handle);
void Sys_FileSeek (int handle, qofs_t position);
int Sys_FileRead (int handle, void *dest, int count);
int Sys_FileWrite (int handle,const void *data, int count);
void Sys_mkdir (const char *path);
qboolean Sys_GetFileTime (const char *path, time_t *out);

int Sys_FileType (const char *path);
/* returns an FS entity type, i.e. FS_ENT_FILE or FS_ENT_DIRECTORY.
 * returns FS_ENT_NONE (0) if no such file or directory is present. */

//
// system IO
//
FUNC_NORETURN void Sys_Quit (void);
FUNC_NORETURN void Sys_Error (const char *error, ...) FUNC_PRINTF(1,2);
// an error will cause the entire program to exit
#ifdef __WATCOMC__
#pragma aux Sys_Error aborts;
#pragma aux Sys_Quit aborts;
#endif

void Sys_Printf (const char *fmt, ...) FUNC_PRINTF(1,2);
// send text to the console

qboolean Sys_Explore (const char *path);
// shows path in file browser

double Sys_DoubleTime (void);

const char *Sys_ConsoleInput (void);
void Sys_InstallDedicatedSignalHandlers (void);
qboolean Sys_HasDedicatedQuitRequest (void);

void Sys_Sleep (unsigned long msecs);
// yield for about 'msecs' milliseconds.

void Sys_SendKeyEvents (void);
// Perform Key_Event () callbacks until the input que is empty

#define SYS_WAIT_TIMEOUT	0
#define SYS_WAIT_EVENT		1
#define SYS_WAIT_INPUT		2

int Sys_WaitForInputOrEvent (double timeout_seconds, void *wait_handle);
// wait_handle comes from NET_QSocketGetReadEvent. Returns -1 if it can't wait on anything.
qboolean Sys_HasPendingInput (void);
qboolean Sys_HasPendingActionInput (void);

int Sys_remove (const char *path);

qboolean Sys_GetExecutablePath(char *out, size_t outsize);
#ifdef __linux__
qboolean Sys_GetAppImagePath(char *out, size_t outsize);
// The .AppImage file this process was started from; false for any other build.
#endif
#ifdef QSSM_APPIMAGE
const char *Sys_GetCABundle(void);
// The host's CA certificate file, or NULL if none was found. Thread safe.
#endif
unsigned long Sys_GetProcessId(void);
qboolean Sys_MakeExecutable(const char *path);
qboolean Sys_LaunchUpdateHelper(const char *helper_path,
	const char *helper_arg, const char *manifest_path, char *error,
	size_t error_size);
qboolean Sys_LaunchProgram(const char *exe_path, const char *working_dir,
	const char *const *args, int num_args, char *error, size_t error_size);
qboolean Sys_RunUpdateSelfTest(const char *exe_path, const char *working_dir,
	const char *selftest_arg, unsigned int timeout_ms, char *error,
	size_t error_size);
qboolean Sys_UpdateWaitForParentExit(uintptr_t wait_token,
	unsigned long fallback_pid, unsigned int timeout_ms);

void Sys_SetDockProgress (float fraction, int port_probe);
// Show platform download progress: macOS Dock badge, Windows taskbar strip or
// Linux launcher progress bar.
// fraction 0..1 shows progress; a negative value clears it.
// port_probe selects "P" instead of an arrow in the macOS progress badge.
// No-op when the shell API is unavailable.

void Sys_IncrementDockNotificationBadge (void);
// Increment the Dock, taskbar or launcher notification count. The badge is
// cleared when the game regains focus.
void Sys_ClearDockNotificationBadge (void);

void Sys_PreparePlayerAlert (void);
void Sys_ShowPlayerAlert (const char *title, const char *body);
void Sys_ClearPlayerAlert (void);
// Tell someone in another app that a player joined or wrote to them, with a
// system notification that returns to the game when clicked. Each replaces the
// one before. Where they are refused or missing, bounce the Dock icon or flash
// the window. Prepare asks macOS for permission, once. Clear withdraws the alert.

#ifdef __APPLE__
void Sys_HideInactiveApp (void);
// Hide the app if another one is in front. Switching back to it shows it again.
#endif

void Sys_SetDockPlayers (int players, int maxplayers);
// Show the server's player count in a ring that fills as the server does, or
// clear it when players is 0. Progress replaces it on the macOS Dock icon, and
// notifications replace it on the Windows taskbar. Linux launchers only take a
// number, which notifications replace too.

#if defined(_WIN32)
qboolean Sys_AppendQuotedArg(char *cmdline, size_t cmdline_size, const char *arg);

// The taskbar button's jump list of recent servers, bookmarks and mods.
void JumpList_Changed (qboolean mods);
// Refresh it soon: the servers changed, or with mods set, the installed or
// current mods did.
void JumpList_Frame (void);
void JumpList_Shutdown (void);
#else
#define JumpList_Changed(mods)	((void)0)
#define JumpList_Frame()	((void)0)
#endif

#if defined(_WIN32) // woods #disablecaps via ironwail
void Sys_ActivateKeyFilter (qboolean active);

// Scans DirectInput game controllers on a worker thread, again after HID
// devices arrive, until stopped. Sys_DirectInputControllers copies the
// MAKELONG(vendor, product) ids of the last scan and returns their count,
// or -1 before the first scan finishes, -2 if SDL must enumerate instead.
// *generation changes with each scan.
void Sys_StartDirectInputWatch (void);
void Sys_StopDirectInputWatch (void);
int Sys_DirectInputControllers (unsigned int *ids, int maxids, unsigned int *generation);
#endif

#endif	/* _QUAKE_SYS_H */

