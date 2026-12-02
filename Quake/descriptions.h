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

#ifndef QUAKE_DESC_H
#define QUAKE_DESC_H

/* Cvar and command descriptions bundled as misc/descriptions.json (generated
   from the QSS-M cvar sheet; see Misc/descriptions.md). Loaded on first use. */

void		Desc_Init (void);

/* NULL when the name has no description. Case-insensitive. */
const char	*Desc_Short (const char *name);
/* The full description, or the short one when the sheet has no longer text. */
const char	*Desc_Long (const char *name);

/* Indexed access in name order, for searches. Loads the file if needed. */
int			Desc_Count (void);
qboolean	Desc_Get (int index, const char **name, const char **shortdesc, const char **longdesc);

#endif /* QUAKE_DESC_H */
