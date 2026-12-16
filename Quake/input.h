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

#ifndef _QUAKE_INPUT_H
#define _QUAKE_INPUT_H

// input.h -- external (non-keyboard) input devices

void IN_Init (void);

void IN_Shutdown (void);

void IN_Commands (void);
// oportunity for devices to stick commands on the script buffer

qboolean IN_StartInputDeviceInfo (char *keyboard, size_t keyboard_size, char *mouse, size_t mouse_size);
qboolean IN_FinishInputDeviceInfo (char *mouse, size_t mouse_size, int *dpi_x, int *dpi_y);

// joy_device keeps SDL2's index into the connected joystick list
int IN_GetJoystickCount (void);
qboolean IN_IsGamepadAt (int index);
const char *IN_GetGamepadNameAt (int index);

// mouse moved by dx and dy pixels; fractional deltas accumulate
void IN_SetCursorPosition(float x, float y);
void IN_MouseMotion(float dx, float dy, float wx, float wy);
#ifdef __APPLE__
const char *IN_GetMacRawMouseStatus(void);
void IN_RestoreConsoleKey(qboolean down);
#endif

typedef enum gyromode_t
{
	GYRO_BUTTON_IGNORED,
	GYRO_BUTTON_ENABLES,
	GYRO_BUTTON_DISABLES,
	GYRO_BUTTON_INVERTS_DIR,

	GYRO_MODE_COUNT,
} gyromode_t;

typedef enum gamepadtype_t
{
	GAMEPAD_NONE,
	GAMEPAD_XBOX,
	GAMEPAD_PLAYSTATION,
	GAMEPAD_NINTENDO,
} gamepadtype_t;

typedef enum gamepadpower_t
{
	GAMEPAD_POWER_UNKNOWN,
	GAMEPAD_POWER_EMPTY,
	GAMEPAD_POWER_LOW,
	GAMEPAD_POWER_MEDIUM,
	GAMEPAD_POWER_FULL,
	GAMEPAD_POWER_WIRED,
} gamepadpower_t;

qboolean IN_HasGyro (void);
float IN_GetRawGyroMagnitude (void);
void IN_StartGyroCalibration (void);
qboolean IN_IsCalibratingGyro (void);
float IN_GetGyroCalibrationProgress (void);

void IN_GetRawLookAxis (float *x, float *y);
void IN_GetRawMoveAxis (float *x, float *y);
void IN_GetRawTriggerAxis (float *left, float *right);

qboolean IN_HasRumble (void);
qboolean IN_HasTriggerRumble (void);
qboolean IN_HasTouchpad (void);
void IN_TestRumble (void);
qboolean IN_HasGamepad (void);
const char *IN_GetGamepadName (void);
gamepadtype_t IN_GetGamepadType (void);
gamepadpower_t IN_GetGamepadPower (void);
int IN_GetLastActiveDeviceType (void);


void IN_SendKeyEvents (void);
// used as a callback for Sys_SendKeyEvents() by some drivers
void IN_PollPendingEvents (void);
qboolean IN_HasPendingEvents (void);

qboolean IN_PasteClipboardFile (void);
// install a supported file path from the clipboard, if one is available

void IN_UpdateInputMode (void);
// do stuff if input mode (text/non-text) changes matter to the keyboard driver

void IN_Move (usercmd_t *cmd);
void IN_MouseMove (usercmd_t *cmd);
// add additional movement on top of the keyboard move cmd

void IN_ClearStates (void);
// restores all button and position states to defaults

// spike - called whenever mouse focus etc has changed (including console toggled). this is optional, but there's still a number of blocking commands, like connect
// doing all the mode, state, etc checks in one place ensures that they're consistent, regardless of what else is happening.
void IN_UpdateGrabs(void);
extern qboolean windowhasfocus;
void IN_DemoScrubCapture(qboolean capture);

#endif	/* _QUAKE_INPUT_H */

