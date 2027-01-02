/*
Copyright (C) 2026 QSS-M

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

#ifndef QUAKE_CVARHISTORY_H
#define QUAKE_CVARHISTORY_H

/* Cvar and command history bundled as misc/history.json (generated from
   Git history by .github/scripts/cvar-history.js). Loaded on first use. */

typedef enum
{
	CVARHIST_ANY = 0,
	CVARHIST_CVAR = 1,
	CVARHIST_CMD = 2
} cvarhistkind_t;

typedef struct
{
	const char		*name;
	const char		*date;		/* "YYYY-MM-DD", or NULL for "2010 or earlier" */
	const char		*engine;	/* "QSS-M", "QSS", "QuakeSpasm", "Quake/FitzQuake" */
	const char		*version;	/* "1.4.1", ..., "unreleased", or NULL (pre-QSS-M) */
	cvarhistkind_t	kind;
} cvarhist_t;

void				CvarHist_Init (void);
void				CvarHist_CheckUpdateOnStartup (void);
const char			*CvarHist_LatestDate (void);

const cvarhist_t	*CvarHist_Find (const char *name, cvarhistkind_t kind);
qboolean			CvarHist_Available (void);

/* Sorting & filtering helpers shared by cvarlist, cmdlist, whatsnew, describe. */
int					CvarHist_CompareDateDesc (const cvarhist_t *a, const char *name_a,
						const cvarhist_t *b, const char *name_b);
qboolean			CvarHist_IsVersionToken (const char *arg);
qboolean			CvarHist_IsYearToken (const char *arg);
qboolean			CvarHist_IsValidEngineFilter (const char *filter);
qboolean			CvarHist_MatchEngine (const char *entry_engine, const char *filter);
qboolean			CvarHist_MatchDate (const cvarhist_t *entry, const char *date_filter);
qboolean			CvarHist_AddedSinceVersion (const cvarhist_t *entry, const char *since_ver);
const char			*CvarHist_DateDisplay (const cvarhist_t *entry);
const char			*CvarHist_EngineShort (const char *engine);
void				CvarHist_FormatDescribeLine (const cvarhist_t *entry, char *buf, size_t bufsize);

#endif /* QUAKE_CVARHISTORY_H */
