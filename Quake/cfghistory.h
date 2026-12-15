/*
Copyright (C) 2026 QSS-M contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#ifndef CFGHISTORY_H
#define CFGHISTORY_H

/*
cfghistory.c -- what changed between config backups.

A worker thread reads the backups newest first and compares each one with the
next older readable one, so callers can poll for results without waiting on
disk. Only settings are compared (cvars, binds, aliases), never comments or
layout, so a new engine version rewriting the file is not a change.

Everything here is main-thread only, apart from the worker itself.
*/

typedef enum
{
	CFGSETTING_CVAR,
	CFGSETTING_BIND,
	CFGSETTING_ALIAS
} cfgsettingtype_t;

typedef struct
{
	cfgsettingtype_t	type;
	char				*name;		// a bind outside map 0 is "<bindmap> <key>"
	char				*oldvalue;	// NULL if it didn't exist
	char				*newvalue;	// NULL if it no longer exists
	qboolean			minor;		// routine churn: colors, volume, video mode, scales
	qboolean			seta;		// user-defined cvar, has to be set with seta
} cfgchange_t;

typedef enum
{
	CFGHISTORY_PENDING,
	CFGHISTORY_READY,
	CFGHISTORY_OLDEST,		// nothing older to compare with
	CFGHISTORY_UNREADABLE
} cfghistorystatus_t;

// paths are full file paths, newest first. Keeps the results of an earlier
// call if it was for the same backups and nothing has written one since.
void CfgHistory_Start (const char *const *paths, int count);

// Stops the worker and waits for it. Needed before writing a backup, since
// Windows can't replace a file the worker has open.
void CfgHistory_Stop (void);

// changes is a vector, owned by the history until the next CfgHistory_Start.
// older receives the index of the backup this one was compared with.
cfghistorystatus_t CfgHistory_Get (int index, const cfgchange_t **changes, int *older);

// Number of backups handled so far.
int CfgHistory_Progress (void);

// True once CfgHistory_Stop has run: the backups, or even the game folder, may
// have changed, and nothing more will be read until the next CfgHistory_Start.
qboolean CfgHistory_Stopped (void);

// What executing this config would change right now. Appends to a vector that
// the caller frees with CfgHistory_FreeChanges.
qboolean CfgHistory_CompareLive (const char *path, cfgchange_t **changes);
void CfgHistory_FreeChanges (cfgchange_t **changes);

// True if the setting holds a credential and its value shouldn't be shown.
qboolean CfgHistory_IsSecret (const cfgchange_t *change);

// Why the setting can't be given this value (NULL removes a bind or alias), as
// a short text for the player. Returns NULL if it can.
const char *CfgHistory_Blocked (const cfgchange_t *change, const char *value);

// Gives the setting this value, through the command buffer where needed.
// Returns false if it's blocked.
qboolean CfgHistory_Apply (const cfgchange_t *change, const char *value);

#endif /* CFGHISTORY_H */
