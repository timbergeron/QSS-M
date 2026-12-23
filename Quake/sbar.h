/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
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

#ifndef _QUAKE_SBAR_H
#define _QUAKE_SBAR_H

// the status bar is only redrawn if something has changed, but if anything
// does, the entire thing will be redrawn for the next vid.numpages frames.

extern	int			sb_lines;			// scan lines to draw

void Sbar_Init (void);
void Sbar_LoadPics (void);
qboolean Sbar_EnsurePics (void);	// false while a post-launch background preload is still warming the cache
void Sbar_InvalidatePics (void);	// marks pics stale after wad reload; next Sbar_EnsurePics reloads them
void Sbar_PreloadFrame (void);		// warms pics incrementally after launch on the render thread

void Sbar_Changed (void);
// call whenever any of the client stats represented on the sbar changes

qboolean Sbar_HandleScoreboardKey (int key, qboolean down);
// handles navigation keys only while the native scoreboard is scrollable

qboolean Sbar_IsLastUnready (void);
// true while even teams wait to start a match and only the local player is not ready

void Sbar_ScoreboardFrame (void);
// resets per-frame native scoreboard input ownership and tracks intermission entry

void Sbar_Draw (void);
// called every frame by screen

void Sbar_IntermissionOverlay (void);
// called each frame after the level has been completed

void Sbar_FinaleOverlay (void);

//csqc needs some of the helpers.
extern int	fragsort[MAX_SCOREBOARD];
extern int	scoreboardlines;
extern int	Sbar_ColorForMap (int m);
void Sbar_SortFrags (qboolean ignorespecs);
void Sbar_PollScoreboardPings (void);	// rate-limited ping/pl refresh, independent of drawing

typedef enum
{
	SBAR_CLOCK_NONE,
	SBAR_CLOCK_ELAPSED,		// counting up
	SBAR_CLOCK_REMAINING,	// counting down
	SBAR_CLOCK_PREMATCH,	// " -0:SS" countdown before a match
	SBAR_CLOCK_SUDDENDEATH
} sbar_clock_kind_t;

typedef struct
{
	sbar_clock_kind_t kind;
	int minutes, seconds;
	qboolean warn;			// drawn red: final minute or sudden death
} sbar_matchclock_t;

qboolean Sbar_GetMatchClock (sbar_matchclock_t *clock);

#endif	/* _QUAKE_SBAR_H */

