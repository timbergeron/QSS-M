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
// sv_edict.c -- entity dictionary

#include "quakedef.h"
#include <errno.h>

const int	type_size[ev_ext_double + 1] = {
	1,					// ev_void
	1,	// sizeof(string_t) / 4		// ev_string
	1,					// ev_float
	3,					// ev_vector
	1,					// ev_entity
	1,					// ev_field
	1,	// sizeof(func_t) / 4		// ev_function
	1,	// sizeof(void *) / 4		// ev_pointer
	1,					// ev_ext_integer
	1,					// ev_ext_uint32
	2,					// ev_ext_sint64
	2,					// ev_ext_uint64
	2					// ev_ext_double
};

static ddef_t	*ED_FieldAtOfs (int ofs);

cvar_t	nomonsters = {"nomonsters", "0", CVAR_NONE};
cvar_t	showflags = {"showflags", "0", CVAR_NONE};
cvar_t	gamecfg = {"gamecfg", "0", CVAR_NONE};
cvar_t	scratch1 = {"scratch1", "0", CVAR_NONE};
cvar_t	scratch2 = {"scratch2", "0", CVAR_NONE};
cvar_t	scratch3 = {"scratch3", "0", CVAR_NONE};
cvar_t	scratch4 = {"scratch4", "0", CVAR_NONE};
cvar_t	savedgamecfg = {"savedgamecfg", "0", CVAR_ARCHIVE};
cvar_t	saved1 = {"saved1", "0", CVAR_ARCHIVE};
cvar_t	saved2 = {"saved2", "0", CVAR_ARCHIVE};
cvar_t	saved3 = {"saved3", "0", CVAR_ARCHIVE};
cvar_t	saved4 = {"saved4", "0", CVAR_ARCHIVE};

extern cvar_t sv_gameplayfix_fishcount;

/*
=================
ED_ClearEdict

Sets everything to NULL
=================
*/
void ED_ClearEdict (edict_t *e)
{
	memset (&e->v, 0, qcvm->progs->entityfields * 4);
	e->swimmonster_start_counted = false;
	e->lastthink = 0;
	e->free = false;
	e->qcreadonly = false;
	qcvm->pushcache_valid = false;	//a reused/new slot may now be a pusher candidate
}

/*
=================
ED_Alloc

Either finds a free edict, or allocates a new one.
Try to avoid reusing an entity that was recently freed, because it
can cause the client to think the entity morphed into something else
instead of being removed and recreated, which can cause interpolated
angles and bad trails.
=================
*/
edict_t *ED_Alloc (void)
{
	int			i;
	edict_t		*e;

	for (i = qcvm->reserved_edicts; i < qcvm->num_edicts; i++)
	{
		e = EDICT_NUM(i);
		// the first couple seconds of server time can involve a lot of
		// freeing and allocating, so relax the replacement policy
		if (e->free && ( e->freetime < 2 || qcvm->time - e->freetime > 0.5 ) )
		{
			ED_ClearEdict (e);
			return e;
		}
	}

	if (i == qcvm->max_edicts) //johnfitz -- use sv.max_edicts instead of MAX_EDICTS
		Host_Error ("ED_Alloc: no free edicts (max_edicts is %i)", qcvm->max_edicts);

	qcvm->num_edicts++;
	qcvm->pushcache_valid = false;	//this path does not go through ED_ClearEdict
	e = EDICT_NUM(i);
	memset(e, 0, qcvm->edict_size); // ericw -- switched sv.edicts to malloc(), so we are accessing uninitialized memory and must fully zero it, not just ED_ClearEdict
	e->baseline = nullentitystate;
	return e;
}

/*
=================
ED_Free

Marks the edict as free
FIXME: walk all entities and NULL out references to this entity
=================
*/
void ED_Free (edict_t *ed)
{
	extern edict_t *bbox_focus;

	// freeing it again would restart its reuse delay and wipe nothing; e.g. walking up to
	// the E1M1 gate in start.bsp, where an onlyregistered trigger killtargets itself
	if (ed->free)
	{
		Con_DPrintf ("ED_Free: edict %i is already free\n", NUM_FOR_EDICT (ed));
		return;
	}

	if (ed == bbox_focus)
		bbox_focus = NULL;

	SV_UnlinkEdict (ed);		// unlink from world bsp

	ed->free = true;
	ed->v.model = 0;
	ed->v.takedamage = 0;
	ed->v.modelindex = 0;
	ed->v.colormap = 0;
	ed->v.skin = 0;
	ed->v.frame = 0;
	VectorCopy (vec3_origin, ed->v.origin);
	VectorCopy (vec3_origin, ed->v.angles);
	ed->v.nextthink = -1;
	ed->v.solid = 0;
	ed->alpha = ENTALPHA_DEFAULT; //johnfitz -- reset alpha for next entity

	ed->freetime = qcvm->time;
	qcvm->pushcache_valid = false;
}

//===========================================================================

/*
============
ED_GlobalAtOfs
============
*/
static ddef_t *ED_GlobalAtOfs (int ofs)
{
	ddef_t		*def;
	int			i;

	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		def = &qcvm->globaldefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
ED_FieldAtOfs
============
*/
static ddef_t *ED_FieldAtOfs (int ofs)
{
	ddef_t		*def;
	int			i;

	for (i = 1; i < qcvm->progs->numfielddefs; i++)
	{
		def = &qcvm->fielddefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
PR_AllocNameIndex

The caller adds its entries from last to first, so that each bucket is in
ascending order and duplicate names still find the lowest index.
============
*/
static void PR_AllocNameIndex (pr_nameindex_t *index, int count)
{
	unsigned int	size = 64, i;

	count = q_max (count, 0);	// corrupt progs
	while (size < (unsigned int)count)
		size <<= 1;
	index->buckets = (int *) malloc (((size_t)size + count) * sizeof(int));
	if (!index->buckets)
		Sys_Error ("PR_AllocNameIndex: out of memory (%d names)", count);
	index->next = index->buckets + size;
	index->mask = size - 1;
	for (i = 0; i < size; i++)
		index->buckets[i] = -1;
}

static void PR_AddNameIndex (pr_nameindex_t *index, int i, const char *name)
{
	int	*bucket = &index->buckets[COM_HashString (name) & index->mask];

	index->next[i] = *bucket;
	*bucket = i;
}

/*
============
PR_BuildNameIndexes

Spawning a map looks up every entity key and classname, and large mods have
thousands of functions. Call once the field and function tables are final.
============
*/
static void PR_BuildNameIndexes (void)
{
	int	i;

	PR_AllocNameIndex (&qcvm->fieldindex, qcvm->progs->numfielddefs);
	for (i = qcvm->progs->numfielddefs - 1; i >= 0; i--)
		PR_AddNameIndex (&qcvm->fieldindex, i, PR_GetString(qcvm->fielddefs[i].s_name));

	PR_AllocNameIndex (&qcvm->functionindex, qcvm->progs->numfunctions);
	for (i = qcvm->progs->numfunctions - 1; i >= 0; i--)
		PR_AddNameIndex (&qcvm->functionindex, i, PR_GetString(qcvm->functions[i].s_name));
}

/*
============
ED_FindField
============
*/
ddef_t *ED_FindField (const char *name)
{
	ddef_t		*def;
	int			i;

	if (qcvm->fieldindex.buckets)
	{
		for (i = qcvm->fieldindex.buckets[COM_HashString (name) & qcvm->fieldindex.mask]; i >= 0; i = qcvm->fieldindex.next[i])
		{
			def = &qcvm->fielddefs[i];
			if ( !strcmp(PR_GetString(def->s_name), name) )
				return def;
		}
		return NULL;
	}

	// still loading, the engine's own fields haven't been merged yet
	for (i = 0; i < qcvm->progs->numfielddefs; i++)
	{
		def = &qcvm->fielddefs[i];
		if ( !strcmp(PR_GetString(def->s_name), name) )
			return def;
	}
	return NULL;
}

/*
*/
int ED_FindFieldOffset (const char *name)
{
	ddef_t		*def = ED_FindField(name);
	if (!def)
		return -1;
	return def->ofs;
}

/*
============
ED_FindGlobal
============
*/
ddef_t *ED_FindGlobal (const char *name)
{
	ddef_t		*def;
	int			i;

	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		def = &qcvm->globaldefs[i];
		if ( !strcmp(PR_GetString(def->s_name), name) )
			return def;
	}
	return NULL;
}


/*
============
ED_FindFunction
============
*/
dfunction_t *ED_FindFunction (const char *fn_name)
{
	dfunction_t		*func;
	int				i;

	if (!qcvm->functionindex.buckets)
		return NULL;	// progs failed to load

	for (i = qcvm->functionindex.buckets[COM_HashString (fn_name) & qcvm->functionindex.mask]; i >= 0; i = qcvm->functionindex.next[i])
	{
		func = &qcvm->functions[i];
		if ( !strcmp(PR_GetString(func->s_name), fn_name) )
			return func;
	}
	return NULL;
}

const char *PR_GetFunctionName (func_t fnum)
{
	if (fnum == 0 || fnum >= (func_t)qcvm->progs->numfunctions)
		return "";

	return PR_GetString(qcvm->functions[fnum].s_name);
}

/*
============
GetEdictFieldValue
============
*/
edict_t *ED_LiveEdictFromOffset(unsigned int offset)
{
	edict_t *ed;
	if (offset % qcvm->edict_size || offset / qcvm->edict_size >= (unsigned int)qcvm->num_edicts)
		return NULL;
	ed = PROG_TO_EDICT(offset);
	return ed->free ? NULL : ed;
}

eval_t *GetEdictFieldValue(edict_t *ed, int fldofs)
{
	if (fldofs < 0)
		return NULL;

	return (eval_t *)((char *)&ed->v + fldofs*4);
}


/*
============
PR_ValidFormatterEdict

True if a QC entity value can be turned into an edict number without
NUM_FOR_EDICT raising a Host_Error (value formatters only inspect data).
============
*/
static qboolean PR_ValidFormatterEdict (int edict)
{
	return edict >= 0 && edict % qcvm->edict_size == 0 && edict / qcvm->edict_size < qcvm->num_edicts;
}

/*
============
PR_ValueString
(etype_t type, eval_t *val)

Returns a string describing *data in a type specific manner
=============
*/
static const char *PR_ValueString (int type, eval_t *val)
{
	static char	line[512];
	ddef_t		*def;
	dfunction_t	*f;

	type &= ~DEF_SAVEGLOBAL;

	switch (type)
	{
	case ev_string:
		q_snprintf (line, sizeof(line), "%s", PR_GetString(val->string));
		break;
	case ev_entity:
		if (!PR_ValidFormatterEdict (val->edict))
			q_snprintf (line, sizeof(line), "entity offset %i (invalid!)", val->edict);
		else
			q_snprintf (line, sizeof(line), "entity %i", NUM_FOR_EDICT(PROG_TO_EDICT(val->edict)) );
		break;
	case ev_function:
		if (val->function >= (func_t)qcvm->progs->numfunctions)
		{
			q_snprintf (line, sizeof(line), "function%u() (invalid!)", (unsigned)val->function);
			break;
		}
		f = qcvm->functions + val->function;
		q_snprintf (line, sizeof(line), "%s()", PR_GetString(f->s_name));
		break;
	case ev_field:
		def = ED_FieldAtOfs ( val->_int );
		if (!def)
			q_snprintf (line, sizeof(line), "field%i (invalid!)", val->_int);
		else
			q_snprintf (line, sizeof(line), ".%s", PR_GetString(def->s_name));
		break;
	case ev_void:
		q_snprintf (line, sizeof(line), "void");
		break;
	case ev_float:
		q_snprintf (line, sizeof(line), "%5.1f", val->_float);
		break;
	case ev_ext_double:
		q_snprintf (line, sizeof(line), "%5.1f", val->_double);
		break;
	case ev_ext_integer:
		sprintf (line, "%i", val->_int);
		break;
	case ev_ext_uint32:
		sprintf (line, "%u", val->_uint32);
		break;
	case ev_ext_sint64:
		sprintf (line, "%"PRIi64, val->_sint64);
		break;
	case ev_ext_uint64:
		sprintf (line, "%"PRIu64, val->_uint64);
		break;
	case ev_vector:
		q_snprintf (line, sizeof(line), "'%5.1f %5.1f %5.1f'", val->vector[0], val->vector[1], val->vector[2]);
		break;
	case ev_pointer:
		q_snprintf (line, sizeof(line), "pointer");
		break;
	default:
		q_snprintf (line, sizeof(line), "bad type %i", type);
		break;
	}

	return line;
}

/*
============
PR_UglyValueString
(etype_t type, eval_t *val)

Returns a string describing *data in a type specific manner
Easier to parse than PR_ValueString
=============
*/
const char *PR_UglyValueString (int type, eval_t *val)
{
	static char	line[1024];
	ddef_t		*def;
	dfunction_t	*f;

	type &= ~DEF_SAVEGLOBAL;

	switch (type)
	{
	case ev_string:
		q_snprintf (line, sizeof(line), "%s", PR_GetString(val->string));
		break;
	case ev_entity:
		if (!PR_ValidFormatterEdict (val->edict))
			q_snprintf (line, sizeof(line), "bad entity offset %i (invalid!)", val->edict);
		else
			q_snprintf (line, sizeof(line), "%i", NUM_FOR_EDICT(PROG_TO_EDICT(val->edict)));
		break;
	case ev_function:
		if (val->function >= (func_t)qcvm->progs->numfunctions)
		{
			q_snprintf (line, sizeof(line), "bad function %u (invalid!)", (unsigned)val->function);
			break;
		}
		f = qcvm->functions + val->function;
		q_snprintf (line, sizeof(line), "%s", PR_GetString(f->s_name));
		break;
	case ev_field:
		def = ED_FieldAtOfs ( val->_int );
		if (!def)
			q_snprintf (line, sizeof(line), "bad field %i (invalid!)", val->_int);
		else
			q_snprintf (line, sizeof(line), "%s", PR_GetString(def->s_name));
		break;
	case ev_void:
		q_snprintf (line, sizeof(line), "void");
		break;
	case ev_float:
		q_snprintf (line, sizeof(line), "%f", val->_float);
		break;
	case ev_ext_integer:
		sprintf (line, "%i", val->_int);
		break;
	case ev_ext_uint32:
		sprintf (line, "%u", val->_uint32);
		break;
	case ev_ext_sint64:
		sprintf (line, "%"PRIi64, val->_sint64);
		break;
	case ev_ext_uint64:
		sprintf (line, "%"PRIu64, val->_uint64);
		break;
	case ev_ext_double:
		q_snprintf (line, sizeof(line), "%f", val->_double);
		break;
	case ev_vector:
		q_snprintf (line, sizeof(line), "%f %f %f", val->vector[0], val->vector[1], val->vector[2]);
		break;
	default:
		q_snprintf (line, sizeof(line), "bad type %i", type);
		break;
	}

	return line;
}

/*
============
PR_GetSaveString

Same as PR_GetString, except it uses known strings from a saved snapshot
instead of the current VM state.
============
*/
static const char *PR_GetSaveString (savedata_t *save, int num)
{
	if (num >= 0 && num < qcvm->stringssize)
		return qcvm->strings + num;
	else if (num < 0 && num >= -save->numknownstrings)
	{
		if (!save->knownstrings[-1 - num])
		{
			SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
			return "";
		}
		return save->knownstrings[-1 - num];
	}
	else
	{
		SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
		return "";
	}
}

/*
============
PR_FormatSaveFloat / PR_FormatSaveDouble

Numbers as savegames write them: plain %f where that is short and reads back
exactly, else enough digits that it does (9 for a float, 17 for a double).
%f alone turns small values into 0 and drops low bits, which shifts thinks by
a frame after a load. Based on QRustyQuake by Cyan.
============
*/
#define	SAVE_NUMBER_MAXLEN	16	// longer than this and %g is shorter

void PR_FormatSaveFloat (char *buf, size_t size, float value)
{
	q_snprintf (buf, size, "%f", value);
	if (strlen (buf) > SAVE_NUMBER_MAXLEN || (float) atof (buf) != value)
		q_snprintf (buf, size, "%.9g", value);
}

void PR_FormatSaveDouble (char *buf, size_t size, double value)
{
	q_snprintf (buf, size, "%f", value);
	if (strlen (buf) > SAVE_NUMBER_MAXLEN || atof (buf) != value)
		q_snprintf (buf, size, "%.17g", value);
}

/*
============
PR_UglySaveValueString

Same as PR_UglyValueString, except it uses data from a saved snapshot
instead of the current VM state.
============
*/
static const char *PR_UglySaveValueString (savedata_t *save, int type, eval_t *val)
{
	static char	line[2048];	// room for a fully escaped string of com_token's length
	ddef_t		*def;
	dfunction_t	*f;
	int			entnum;
	char		num[3][64];

	type &= ~DEF_SAVEGLOBAL;

	switch (type)
	{
	case ev_string:
		{	// escape quotes, backslashes and newlines so the string survives the
			// round trip (see COM_ParseEscapedQuotes); engines without \" support
			// still decode \\ and \n through their ED_NewString.
			// the limit counts source characters, as the unescaped writer did, and
			// matches what com_token can hold once the loader has decoded it
			const char	*in = PR_GetSaveString(save, val->string);
			size_t		out = 0, n;
			for (n = 0; *in && n < sizeof(com_token) - 1; in++, n++)
			{
				char esc = (*in == '\"') ? '\"' : (*in == '\\') ? '\\' : (*in == '\n') ? 'n' : 0;
				if (esc)
					line[out++] = '\\';
				line[out++] = esc ? esc : *in;
			}
			line[out] = '\0';
		}
		break;
	case ev_entity:
		if (val->edict < 0 || val->edict % qcvm->edict_size)
		{
			SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
			q_snprintf (line, sizeof(line), "0");
			break;
		}
		entnum = val->edict / qcvm->edict_size;
		if (entnum >= save->num_edicts)
		{
			SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
			q_snprintf (line, sizeof(line), "0");
			break;
		}
		q_snprintf (line, sizeof(line), "%i", entnum);
		break;
	case ev_function:
		if (val->function >= (func_t)qcvm->progs->numfunctions)
		{
			SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
			line[0] = '\0';
			break;
		}
		f = qcvm->functions + val->function;
		q_snprintf (line, sizeof(line), "%s", PR_GetSaveString(save, f->s_name));
		break;
	case ev_field:
		def = ED_FieldAtOfs ( val->_int );
		if (!def)
		{
			SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
			line[0] = '\0';
			break;
		}
		q_snprintf (line, sizeof(line), "%s", PR_GetSaveString(save, def->s_name));
		break;
	case ev_void:
		q_snprintf (line, sizeof(line), "void");
		break;
	case ev_float:
		PR_FormatSaveFloat (line, sizeof(line), val->_float);
		break;
	case ev_ext_integer:
		sprintf (line, "%i", val->_int);
		break;
	case ev_ext_uint32:
		sprintf (line, "%u", val->_uint32);
		break;
	case ev_ext_sint64:
		sprintf (line, "%"PRIi64, val->_sint64);
		break;
	case ev_ext_uint64:
		sprintf (line, "%"PRIu64, val->_uint64);
		break;
	case ev_ext_double:
		PR_FormatSaveDouble (line, sizeof(line), val->_double);
		break;
	case ev_vector:
		for (int i = 0; i < 3; i++)
			PR_FormatSaveFloat (num[i], sizeof(num[i]), val->vector[i]);
		q_snprintf (line, sizeof(line), "%s %s %s", num[0], num[1], num[2]);
		break;
	default:
		q_snprintf (line, sizeof(line), "bad type %i", type);
		break;
	}

	return line;
}

/*
============
PR_GlobalString

Returns a string with a description and the contents of a global,
padded to 20 field width
============
*/
const char *PR_GlobalString (int ofs)
{
	static char	line[512];
	const char	*s;
	int		i;
	static const int lastchari = Q_COUNTOF(line) - 2;
	ddef_t		*def;
	void		*val;

	val = (void *)&qcvm->globals[ofs];
	def = ED_GlobalAtOfs(ofs);
	if (!def)
		q_snprintf (line, sizeof(line), "%i(?)", ofs);
	else
	{
		s = PR_ValueString (def->type, (eval_t *)val);
		q_snprintf (line, sizeof(line), "%i(%s)%s", ofs, PR_GetString(def->s_name), s);
	}

	i = strlen(line);
	for ( ; i < 20; i++)
		strcat (line, " ");

	if (i < lastchari)
		strcat (line, " ");
	else
		line[lastchari] = ' ';

	return line;
}

const char *PR_GlobalStringNoContents (int ofs)
{
	static char	line[512];
	int		i;
	static const int lastchari = Q_COUNTOF(line) - 2;
	ddef_t		*def;

	def = ED_GlobalAtOfs(ofs);
	if (!def)
		q_snprintf (line, sizeof(line), "%i(?)", ofs);
	else
		q_snprintf (line, sizeof(line), "%i(%s)", ofs, PR_GetString(def->s_name));

	i = strlen(line);
	for ( ; i < 20; i++)
		strcat (line, " ");

	if (i < lastchari)
		strcat (line, " ");
	else
		line[lastchari] = ' ';

	return line;
}

// Zero means the field is skipped. Otherwise return its size in QuakeC words.
static byte ED_RelevantFieldWords (const ddef_t *d)
{
	const char *name = PR_GetString(d->s_name);
	size_t len = strlen(name);
	int type = d->type & ~DEF_SAVEGLOBAL;

	if (len > 1 && name[len - 2] == '_')
		return 0;
	if (type < 0 || type >= (int)countof(type_size))
		return 0;
	return (byte)type_size[type];
}

/*
=============
ED_IsRelevantField

Returns true if the field should be printed by the edict command:
- not a _x/_y/_z variable
- non-zero contents
=============
*/
qboolean ED_IsRelevantField (edict_t *ed, ddef_t *d)
{
	int			words = ED_RelevantFieldWords(d);
	int			*v;
	int			i;

	if (!words)
		return false;

	v = (int *)((char *)&ed->v + d->ofs * 4);
	for (i = 0; i < words; i++)
	{
		if (v[i])
			return true;
	}

	return false;
}

/*
=============
ED_AppendFlagString
=============
*/
static void ED_AppendFlagString (char *dst, size_t dstsize, const char *desc)
{
	if (*dst)
		q_strlcat (dst, " | ", dstsize);
	q_strlcat (dst, desc, dstsize);
}

/*
=============
ED_FieldValueString
=============
*/
const char *ED_FieldValueString (edict_t *ed, ddef_t *d)
{
	static char str[1024];
	int ofs = d->ofs * 4;
	eval_t *val = (eval_t *)((char *)&ed->v + ofs);

	if (ofs == offsetof (entvars_t, movetype) && val->_float == (int)val->_float)
	{
		switch ((int)val->_float)
		{
		#define MOVETYPE_CASE(x) case x: return #x
		MOVETYPE_CASE (MOVETYPE_NONE);
		MOVETYPE_CASE (MOVETYPE_ANGLENOCLIP);
		MOVETYPE_CASE (MOVETYPE_ANGLECLIP);
		MOVETYPE_CASE (MOVETYPE_WALK);
		MOVETYPE_CASE (MOVETYPE_STEP);
		MOVETYPE_CASE (MOVETYPE_FLY);
		MOVETYPE_CASE (MOVETYPE_TOSS);
		MOVETYPE_CASE (MOVETYPE_PUSH);
		MOVETYPE_CASE (MOVETYPE_NOCLIP);
		MOVETYPE_CASE (MOVETYPE_FLYMISSILE);
		MOVETYPE_CASE (MOVETYPE_BOUNCE);
		MOVETYPE_CASE (MOVETYPE_EXT_BOUNCEMISSILE);
		MOVETYPE_CASE (MOVETYPE_EXT_FOLLOW);
		#undef MOVETYPE_CASE
		default:
			break;
		}
	}

	if (ofs == offsetof (entvars_t, solid) && val->_float == (int)val->_float)
	{
		switch ((int)val->_float)
		{
		#define SOLID_CASE(x) case x: return #x
		SOLID_CASE (SOLID_NOT);
		SOLID_CASE (SOLID_TRIGGER);
		SOLID_CASE (SOLID_BBOX);
		SOLID_CASE (SOLID_SLIDEBOX);
		SOLID_CASE (SOLID_BSP);
		SOLID_CASE (SOLID_EXT_CORPSE);
		SOLID_CASE (SOLID_EXT_BSPTRIGGER);
		#undef SOLID_CASE
		default:
			break;
		}
	}

	if (ofs == offsetof (entvars_t, deadflag) && val->_float == (int)val->_float)
	{
		switch ((int)val->_float)
		{
		#define DEAD_CASE(x) case x: return #x
		DEAD_CASE (DEAD_NO);
		DEAD_CASE (DEAD_DYING);
		DEAD_CASE (DEAD_DEAD);
		#undef DEAD_CASE
		default:
			break;
		}
	}

	if (ofs == offsetof (entvars_t, takedamage) && val->_float == (int)val->_float)
	{
		switch ((int)val->_float)
		{
		#define TAKEDAMAGE_CASE(x) case x: return #x
		TAKEDAMAGE_CASE (DAMAGE_NO);
		TAKEDAMAGE_CASE (DAMAGE_YES);
		TAKEDAMAGE_CASE (DAMAGE_AIM);
		#undef TAKEDAMAGE_CASE
		default:
			break;
		}
	}

	if ((ofs == offsetof (entvars_t, flags)
		|| ofs == offsetof (entvars_t, spawnflags)
		|| ofs == offsetof (entvars_t, effects))
		&& val->_float == (int)val->_float)
	{
		int bits = (int)val->_float;
		str[0] = '\0';

		#define BIT_CASE(f) do { if (bits & (int)(f)) { bits ^= (int)(f); ED_AppendFlagString (str, sizeof (str), #f); } } while (0)

		if (ofs == offsetof (entvars_t, flags))
		{
			BIT_CASE (FL_FLY);
			BIT_CASE (FL_SWIM);
			BIT_CASE (FL_CONVEYOR);
			BIT_CASE (FL_CLIENT);
			BIT_CASE (FL_INWATER);
			BIT_CASE (FL_MONSTER);
			BIT_CASE (FL_GODMODE);
			BIT_CASE (FL_NOTARGET);
			BIT_CASE (FL_ITEM);
			BIT_CASE (FL_ONGROUND);
			BIT_CASE (FL_PARTIALGROUND);
			BIT_CASE (FL_WATERJUMP);
			BIT_CASE (FL_JUMPRELEASED);
		}
		else if (ofs == offsetof (entvars_t, spawnflags))
		{
			BIT_CASE (SPAWNFLAG_NOT_EASY);
			BIT_CASE (SPAWNFLAG_NOT_MEDIUM);
			BIT_CASE (SPAWNFLAG_NOT_HARD);
			BIT_CASE (SPAWNFLAG_NOT_DEATHMATCH);
		}
		else if (ofs == offsetof (entvars_t, effects))
		{
			BIT_CASE (EF_BRIGHTFIELD);
			BIT_CASE (EF_MUZZLEFLASH);
			BIT_CASE (EF_BRIGHTLIGHT);
			BIT_CASE (EF_DIMLIGHT);
			BIT_CASE (EF_ADDITIVE);
			BIT_CASE (EF_BLUE);
			BIT_CASE (EF_RED);
			BIT_CASE (EF_FULLBRIGHT);
			BIT_CASE (EF_NOSHADOW);
			BIT_CASE (EF_GREEN);
			BIT_CASE (EF_CANDLELIGHT);
			BIT_CASE (EF_NOMODELFLAGS);
		}

		#undef BIT_CASE

		while (bits)
		{
			int lowest = bits & -bits;
			bits ^= lowest;
			ED_AppendFlagString (str, sizeof (str), va ("%d", lowest));
		}

		return str;
	}

	if (ofs == offsetof (entvars_t, nextthink) && val->_float)
	{
		q_snprintf (str, sizeof (str), " %7.1f (%+.2f)", val->_float, val->_float - qcvm->time);
		return str;
	}

	return PR_ValueString (d->type, val);
}


/*
=============
ED_Print

For debugging
=============
*/
void ED_Print (edict_t *ed)
{
	ddef_t	*d;
	int		i, l;
	const char	*name;

	if (ed->free)
	{
		Con_Printf ("FREE\n");
		return;
	}

	Con_SafePrintf("\nEDICT %i:\n", NUM_FOR_EDICT(ed)); //johnfitz -- was Con_Printf
	for (i = 1; i < qcvm->progs->numfielddefs; i++)
	{
		d = &qcvm->fielddefs[i];
		if (!ED_IsRelevantField(ed, d))
			continue;

		name = PR_GetString(d->s_name);
		l = strlen (name);
		Con_SafePrintf ("%s", name); //johnfitz -- was Con_Printf
		while (l++ < 15)
			Con_SafePrintf (" "); //johnfitz -- was Con_Printf

		Con_SafePrintf ("%s\n", ED_FieldValueString(ed, d)); //johnfitz -- was Con_Printf
	}
}

/*
=============
ED_Write

For savegames
=============
*/
static qboolean ED_WriteLine(FILE *file, char **buffer, size_t *size, const char *fmt, ...) FUNC_PRINTF(4, 5);
static qboolean ED_WriteLine(FILE *file, char **buffer, size_t *size, const char *fmt, ...)
{
	int length;
	va_list ap;
	va_start(ap, fmt);
	length = file ? vfprintf(file, fmt, ap) : q_vsnprintf(*buffer, *size, fmt, ap);
	va_end(ap);
	if (file)
		return length >= 0;
	if (length < 0 || (size_t)length >= *size)
		return false;
	*buffer += length;
	*size -= length;
	return true;
}

static qboolean ED_EmitEntity(FILE *f, char *buffer, size_t size, edict_t *ed)
{
	ddef_t	*d;
	int		*v;
	int		i;
	const char	*name;

	if (!ED_WriteLine(f, &buffer, &size, "{\n"))
		return false;

	if (ed->free)
	{
		return ED_WriteLine(f, &buffer, &size, "}\n");
	}

	for (i = 1; i < qcvm->progs->numfielddefs; i++)
	{
		d = &qcvm->fielddefs[i];
		if (!ED_IsRelevantField(ed, d))
			continue;

		name = PR_GetString(d->s_name);
		v = (int *)((char *)&ed->v + d->ofs*4);
		if (!ED_WriteLine(f, &buffer, &size, "\"%s\" \"%s\"\n",
			name, PR_UglyValueString(d->type, (eval_t *)v)))
			return false;
	}

	//johnfitz -- save entity alpha manually when progs.dat doesn't know about alpha
	if (qcvm->extfields.alpha < 0 && ed->alpha != ENTALPHA_DEFAULT &&
		!ED_WriteLine(f, &buffer, &size, "\"alpha\" \"%f\"\n", ENTALPHA_TOSAVE(ed->alpha)))
		return false;
	//johnfitz

	return ED_WriteLine(f, &buffer, &size, "}\n");
}

void ED_Write(FILE *f, edict_t *ent)
{
	ED_EmitEntity(f, NULL, 0, ent);
}

qboolean ED_WriteToBuffer(char *buffer, size_t size, edict_t *ent)
{
	return size && ED_EmitEntity(NULL, buffer, size, ent);
}

/*
=============
ED_WriteSave

For background savegames
=============
*/
void ED_WriteSave (savedata_t *save, edict_t *ed)
{
	ddef_t	*d;
	int		*v;
	int		i, j, words;

	fprintf (save->file, "{ // #%d\n", SAVE_NUM_FOR_EDICT (save, ed));

	if (ed->free)
	{
		fprintf (save->file, "}\n");
		return;
	}

	for (i = 1; i < qcvm->progs->numfielddefs; i++)
	{
		words = qcvm->savefield_words[i];
		if (!words)
			continue;

		d = &qcvm->fielddefs[i];
		v = (int *)((char *)&ed->v + d->ofs * 4);
		for (j = 0; j < words && !v[j]; j++)
			;
		if (j == words)
			continue;

		fprintf (save->file, "\"%s\" \"%s\"\n", PR_GetSaveString(save, d->s_name),
			PR_UglySaveValueString(save, d->type, (eval_t *)v));
	}

	//johnfitz -- save entity alpha manually when progs.dat doesn't know about alpha
	if (qcvm->extfields.alpha<0 && ed->alpha != ENTALPHA_DEFAULT)
		fprintf (save->file, "\"alpha\" \"%f\"\n", ENTALPHA_TOSAVE(ed->alpha));
	//johnfitz

	fprintf (save->file, "}\n");
}

void ED_PrintNum (int ent)
{
	ED_Print (EDICT_NUM(ent));
}

/*
=============
ED_PrintEdicts

For debugging, prints all the entities in the current server
=============
*/
void ED_PrintEdicts (void)
{
	int		i;

	if (!sv.active)
		return;

	PR_SwitchQCVM(&sv.qcvm);
	Con_Printf ("%i entities\n", qcvm->num_edicts);
	for (i = 0; i < qcvm->num_edicts; i++)
		ED_PrintNum (i);
	PR_SwitchQCVM(NULL);
}

/*
=============
ED_PrintEdict_f

For debugging, prints a single edicy
=============
*/
static void ED_PrintEdict_f (void)
{
	int		i;

	if (!sv.active)
		return;

	i = Q_atoi (Cmd_Argv(1));
	PR_SwitchQCVM(&sv.qcvm);
	if (i < 0 || i >= qcvm->num_edicts)
		Con_Printf("Bad edict number\n");
	else
	{
		if (Cmd_Argc() == 2 || svs.maxclients != 1)	//edict N
			ED_PrintNum (i);
		else					//edict N FLD ...
		{
			ddef_t *def = ED_FindField(Cmd_Argv(2));
			if (!def)
				Con_Printf("Field %s not defined\n", Cmd_Argv(2));
			else if (Cmd_Argc() < 4)
				Con_Printf("Edict %u.%s==%s\n", i, PR_GetString(def->s_name), PR_UglyValueString(def->type&~DEF_SAVEGLOBAL, (eval_t *)((char *)&EDICT_NUM(i)->v + def->ofs*4)));
			else
				ED_ParseEpair((void *)&EDICT_NUM(i)->v, def, Cmd_Argv(3), false);
		}

	}
	PR_SwitchQCVM(NULL);
}

static qboolean ED_FieldMatches (const edict_t *ed, const ddef_t *field,
	const char *wanted, const vec3_t number, double precise)
{
	eval_t value = {0};
	int type = field->type & ~DEF_SAVEGLOBAL;
	ddef_t *definition;

	/* QuakeC fields use four-byte offsets, including 64-bit values. */
	memcpy(&value, (const byte *)&ed->v + field->ofs * 4, type_size[type] * 4);
	switch (type)
	{
	case ev_string:
		return !strcmp(PR_GetString(value.string), wanted);
	case ev_float:
		return value._float == number[0];
	case ev_vector:
		return VectorCompare(value.vector, number);
	case ev_ext_double:
		return value._double == precise;
	case ev_entity:
		if (value.edict < 0 || value.edict % qcvm->edict_size ||
			value.edict / qcvm->edict_size >= qcvm->num_edicts)
			return false;
		break;
	case ev_function:
		if (value.function >= (func_t)qcvm->progs->numfunctions)
			return false;
		break;
	case ev_field:
		definition = ED_FieldAtOfs(value._int);
		return definition && !strcmp(PR_GetString(definition->s_name), wanted);
	case ev_ext_integer:
	case ev_ext_uint32:
	case ev_ext_sint64:
	case ev_ext_uint64:
		break;
	default:
		return false;
	}
	return !strcmp(PR_UglyValueString(type, &value), wanted);
}

static qboolean ED_ParseFieldVector (const char *text, vec3_t vector)
{
	int i;
	char *end;

	for (i = 0; i < 3; i++)
	{
		errno = 0;
		vector[i] = strtof(text, &end);
		if (end == text || !isfinite(vector[i]) || (errno == ERANGE && vector[i] == 0) ||
			(*end && !isspace((unsigned char)*end)))
			return false;
		text = end;
	}
	while (isspace((unsigned char)*text))
		text++;
	return !*text;
}

static void ED_FindEdicts_f (void)
{
	const char *classname = NULL, *fieldname = NULL, *wanted = NULL;
	ddef_t *field = NULL;
	edict_t *player = NULL;
	vec3_t number = {0, 0, 0};
	double radius = 0, precise = 0;
	char *end;
	int i, matches = 0;
	qboolean use_near = false;

	for (i = 1; i < Cmd_Argc();)
	{
		const char *option = Cmd_Argv(i++);
		if (!strcmp(option, "class") && !classname && i < Cmd_Argc())
			classname = Cmd_Argv(i++);
		else if (!strcmp(option, "field") && !fieldname && i + 1 < Cmd_Argc())
		{
			fieldname = Cmd_Argv(i++);
			wanted = Cmd_Argv(i++);
		}
		else if (!strcmp(option, "near") && !use_near && i < Cmd_Argc())
		{
			const char *distance = Cmd_Argv(i++);
			errno = 0;
			radius = strtod(distance, &end);
			if (end == distance || *end || !isfinite(radius) || radius < 0 ||
				(errno == ERANGE && radius == 0))
			{
				Con_Printf("edictfind: near requires a nonnegative distance\n");
				goto usage;
			}
			use_near = true;
		}
		else
			goto usage;
	}
	if (!classname && !fieldname && !use_near)
		goto usage;
	if (!sv.active)
	{
		Con_Printf("edictfind: start a local server first\n");
		return;
	}
	if (use_near)
	{
		for (i = 0; !isDedicated && i < svs.maxclients; i++)
		{
			const client_t *client = &svs.clients[i];
			if (client->active && client->spawned && SV_IsLocalClient(client))
			{
				player = client->edict;
				break;
			}
		}
		if (!player)
		{
			Con_Printf("edictfind: near requires a spawned local player\n");
			return;
		}
	}

	PR_SwitchQCVM(&sv.qcvm);
	if (fieldname)
	{
		unsigned int type;
		field = ED_FindField(fieldname);
		if (!field)
		{
			Con_Printf("edictfind: unknown field %s\n", fieldname);
			goto done;
		}
		type = field->type & ~DEF_SAVEGLOBAL;
		if (type >= Q_COUNTOF(type_size) || type == ev_void || type == ev_pointer ||
			field->ofs + type_size[type] > qcvm->progs->entityfields)
		{
			Con_Printf("edictfind: cannot compare field %s\n", fieldname);
			goto done;
		}
		switch (type)
		{
		case ev_float:
		case ev_ext_double:
			errno = 0;
			if (type == ev_float)
				number[0] = strtof(wanted, &end);
			else
				precise = strtod(wanted, &end);
			if (end == wanted || *end || !isfinite(number[0]) || !isfinite(precise) ||
				(errno == ERANGE && number[0] == 0 && precise == 0))
			{
				Con_Printf("edictfind: %s requires a finite number\n", fieldname);
				goto field_usage;
			}
			break;
		case ev_vector:
			if (!ED_ParseFieldVector(wanted, number))
			{
				Con_Printf("edictfind: %s requires a quoted vector, e.g. \"0 0 0\"\n", fieldname);
				goto field_usage;
			}
			break;
		default:
			break;
		}
	}
	for (i = 0; i < qcvm->num_edicts; i++)
	{
		edict_t *ed = EDICT_NUM(i);
		const char *name;

		if (ed->free)
			continue;
		name = PR_GetString(ed->v.classname);
		if (classname && q_strcasecmp(name, classname))
			continue;
		if (player)
		{
			double x = (double)ed->v.origin[0] - player->v.origin[0];
			double y = (double)ed->v.origin[1] - player->v.origin[1];
			double z = (double)ed->v.origin[2] - player->v.origin[2];
			if (i == 0 || ed == player || x*x + y*y + z*z > radius*radius)
				continue;
		}
		if (field && !ED_FieldMatches(ed, field, wanted, number, precise))
			continue;
		Con_SafePrintf("%5d  %-24s  %g %g %g\n", i, name,
			ed->v.origin[0], ed->v.origin[1], ed->v.origin[2]);
		matches++;
	}
	Con_Printf("%d matching edict%s\n", matches, matches == 1 ? "" : "s");

done:
	PR_SwitchQCVM(NULL);
	return;

field_usage:
	PR_SwitchQCVM(NULL);
usage:
	Con_Printf("usage: edictfind [class <classname>] [field <name> <value>] [near <units>]\n");
}

typedef struct
{
	int *remaining;		/* edictlinks: print each link, stop at zero */
	char *names[2];		/* overlay: collect field names, [0] out, [1] in */
	size_t namesize;
} ed_linksink_t;

static void ED_ReportEntityLink (ed_linksink_t *sink, int dir, edict_t *from, edict_t *to, const char *field)
{
	if (!sink)
		return;
	if (sink->remaining)
	{
		if (!*sink->remaining)
			return;
		--*sink->remaining;
		Con_SafePrintf("%d %s --%s--> %d %s\n",
			NUM_FOR_EDICT(from), PR_GetString(from->v.classname), field,
			NUM_FOR_EDICT(to), PR_GetString(to->v.classname));
	}
	else
	{
		char *names = sink->names[dir == ED_LINK_IN];
		if (!names)
			return;
		if (*names)
			q_strlcat(names, " ", sink->namesize);
		q_strlcat(names, field, sink->namesize);
	}
}

static int ED_EntityLinkFlags (edict_t *focus, edict_t *other, int directions, ed_linksink_t *sink)
{
	int links = 0;
	int focus_prog = EDICT_TO_PROG(focus);
	int other_prog = EDICT_TO_PROG(other);
	const char *target;
	int i;

	if (focus == other)
		return 0;

	if (directions & ED_LINK_OUT)
	{
		target = PR_GetString(focus->v.target);
		if (*target && !strcmp(target, PR_GetString(other->v.targetname)))
		{
			links |= ED_LINK_OUT;
			ED_ReportEntityLink(sink, ED_LINK_OUT, focus, other, "target");
		}
	}
	if (directions & ED_LINK_IN)
	{
		target = PR_GetString(other->v.target);
		if (*target && !strcmp(target, PR_GetString(focus->v.targetname)))
		{
			links |= ED_LINK_IN;
			ED_ReportEntityLink(sink, ED_LINK_IN, other, focus, "target");
		}
	}
	/* Without a sink only the flags matter, so stop once every direction is found. */
	for (i = 1; i < qcvm->progs->numfielddefs &&
		(!sink ? links != directions : !sink->remaining || *sink->remaining > 0); i++)
	{
		const ddef_t *field = &qcvm->fielddefs[i];
		int ofs = field->ofs * 4;
		int a, b;

		/* chain is temporary scratch space for QuakeC findradius. */
		if ((field->type & ~DEF_SAVEGLOBAL) != ev_entity || field->ofs >= qcvm->progs->entityfields ||
			ofs == offsetof(entvars_t, chain))
			continue;
		a = *(const int *)((const byte *)&focus->v + ofs);
		b = *(const int *)((const byte *)&other->v + ofs);
		/* Zero is also the default value of every unset entity field. */
		if ((directions & ED_LINK_OUT) && other_prog && a == other_prog)
		{
			links |= ED_LINK_OUT;
			ED_ReportEntityLink(sink, ED_LINK_OUT, focus, other, PR_GetString(field->s_name));
		}
		if ((directions & ED_LINK_IN) && focus_prog && b == focus_prog)
		{
			links |= ED_LINK_IN;
			ED_ReportEntityLink(sink, ED_LINK_IN, other, focus, PR_GetString(field->s_name));
		}
	}
	return links;
}

int ED_EntityLinks (edict_t *focus, edict_t *other, int directions)
{
	return ED_EntityLinkFlags(focus, other, directions, NULL);
}

/* Space-separated names of the fields linking focus to other (out) and other to focus (in). */
int ED_EntityLinkNames (edict_t *focus, edict_t *other, char *out, char *in, size_t size)
{
	ed_linksink_t sink = {NULL, {out, in}, size};

	if (out)
		*out = 0;
	if (in)
		*in = 0;
	return ED_EntityLinkFlags(focus, other, ED_LINK_OUT | ED_LINK_IN, &sink);
}

static void ED_EntityLinks_f (void)
{
	extern edict_t *bbox_focus;
	enum { LINK_LIMIT = 128 };
	struct { int entity, depth; } queue[LINK_LIMIT];
	byte visited[MAX_EDICTS] = {0};
	const char *start = Cmd_Argv(1);
	const char *direction = Cmd_Argv(2);
	const char *depth_arg = Cmd_Argv(3);
	int directions = ED_LINK_OUT, head, tail = 1, remaining = LINK_LIMIT;
	ed_linksink_t sink = {&remaining, {NULL, NULL}, 0};
	long root = 0, depth = 4;
	char *end;
	qboolean use_focus = Cmd_Argc() == 1 || !strcmp(start, "look");

	if (Cmd_Argc() > 4)
		goto usage;
	if (!use_focus)
	{
		root = strtol(start, &end, 10);
		if (end == start || *end || root < 0 || root >= MAX_EDICTS)
			goto usage;
	}
	if (Cmd_Argc() >= 3)
	{
		if (!strcmp(direction, "in"))
			directions = ED_LINK_IN;
		else if (strcmp(direction, "out"))
			goto usage;
	}
	if (Cmd_Argc() >= 4)
	{
		depth = strtol(depth_arg, &end, 10);
		if (end == depth_arg || *end || depth < 1 || depth > 8)
			goto usage;
	}
	if (!sv.active)
	{
		Con_Printf("edictlinks: start a local server first\n");
		return;
	}
	PR_SwitchQCVM(&sv.qcvm);
	if (use_focus)
		root = bbox_focus ? NUM_FOR_EDICT(bbox_focus) : -1;
	if (root < 0 || root >= qcvm->num_edicts || EDICT_NUM(root)->free)
	{
		Con_Printf("edictlinks: no live edict selected (enable r_showfields or supply an edict number)\n");
		goto done;
	}

	queue[0].entity = (int)root;
	queue[0].depth = 0;
	visited[root] = true;
	for (head = 0; head < tail; head++)
	{
		edict_t *from = EDICT_NUM(queue[head].entity);
		int next_depth = queue[head].depth + 1;
		int i;

		for (i = 0; i < qcvm->num_edicts; i++)
		{
			edict_t *other = EDICT_NUM(i);
			if (other->free || !ED_EntityLinkFlags(from, other, directions, &sink))
				continue;
			if (!remaining)
			{
				Con_Printf("edictlinks: reached the %d-link output limit\n", LINK_LIMIT);
				goto done;
			}
			if (!visited[i] && next_depth < depth)
			{
				visited[i] = true;
				queue[tail].entity = i;
				queue[tail++].depth = next_depth;
			}
		}
	}
	if (remaining == LINK_LIMIT)
		Con_Printf("edictlinks: no %s links from edict %ld\n",
			directions == ED_LINK_OUT ? "outgoing" : "incoming", root);

done:
	PR_SwitchQCVM(NULL);
	return;

usage:
	Con_Printf("usage: edictlinks [<edict number>|look] [out|in] [<depth>] (depth 1-8)\n");
}

/*
=============
Local server command completion -- woods #iwtabcomplete
=============
*/
static void ED_CompleteFields(const char *partial)
{
	int i;
	for (i = 1; i < qcvm->progs->numfielddefs; i++)
	{
		const char *name = PR_GetString (qcvm->fielddefs[i].s_name);
		size_t len = strlen (name);

		// skip the _x/_y/_z component aliases of vector fields
		if (len > 2 && name[len - 2] == '_' && (name[len - 1] == 'x' || name[len - 1] == 'y' || name[len - 1] == 'z'))
			continue;
		Con_AddToTabList (name, partial, "field", NULL);
	}
}

static void ED_CompleteNames(const char *partial, qboolean targets)
{
	int i;
	for (i = 0; i < qcvm->num_edicts; i++)
	{
		edict_t *ed = EDICT_NUM(i);
		const char *name;
		if (ed->free)
			continue;
		name = PR_GetString(targets ? ed->v.targetname : ed->v.classname);
		if (*name && !strpbrk(name, " \t\r\n;\""))
			Con_AddToTabList(name, partial, "#", NULL);
	}
}

static void ED_CompleteFind(const char *partial)
{
	int i, last = Cmd_Argc() - 1;
	qboolean have_class = false, have_field = false, have_near = false;

	for (i = 1; i < last;)
	{
		const char *option = Cmd_Argv(i++);
		if (!strcmp(option, "class") && !have_class)
		{
			have_class = true;
			if (i == last)
			{
				ED_CompleteNames(partial, false);
				return;
			}
			i++;
		}
		else if (!strcmp(option, "field") && !have_field)
		{
			have_field = true;
			if (i == last)
			{
				ED_CompleteFields(partial);
				return;
			}
			if (i + 1 == last)
			{
				if (!strcmp(Cmd_Argv(i), "targetname"))
					ED_CompleteNames(partial, true);
				return;
			}
			i += 2;
		}
		else if (!strcmp(option, "near") && !have_near)
		{
			have_near = true;
			i++;
		}
		else
			return;
	}
	if (i != last)
		return;
	if (!have_class)
		Con_AddToTabList("class", partial, NULL, NULL);
	if (!have_field)
		Con_AddToTabList("field", partial, NULL, NULL);
	if (!have_near && !isDedicated)
		Con_AddToTabList("near", partial, NULL, NULL);
}

static void ED_Command_Completion_f (const char *partial)
{
	int i;

	if (!sv.active || qcvm)
		return;

	PR_SwitchQCVM (&sv.qcvm);
	if (!q_strcasecmp(Cmd_Argv(0), "edictfind"))
		ED_CompleteFind(partial);
	else if (!q_strcasecmp(Cmd_Argv(0), "disassemble"))
	{
		if (Cmd_Argc() == 2)
			for (i = 1; i < qcvm->progs->numfunctions; i++)
			{
				const dfunction_t *fn = &qcvm->functions[i];
				const char *name = PR_GetString(fn->s_name);
				if (*name && !strpbrk(name, " \t\r\n;\""))
					Con_AddToTabList(name, partial, fn->first_statement <= 0 ? "builtin" : "function", NULL);
			}
	}
	else if (Cmd_Argc () == 2)
	{
		if (!q_strcasecmp(Cmd_Argv(0), "edictlinks"))
			Con_AddToTabList("look", partial, "focused entity", NULL);
		for (i = 0; i < qcvm->num_edicts; i++)
		{
			edict_t *ed = EDICT_NUM (i);
			const char *classname;

			if (ed->free)
				continue;
			classname = PR_GetString (ed->v.classname);
			Con_AddToTabList (va ("%d", i), partial, (classname && *classname) ? classname : NULL, NULL);
		}
	}
	else if (Cmd_Argc() == 3 && !q_strcasecmp(Cmd_Argv(0), "edictlinks"))
	{
		Con_AddToTabList("in", partial, NULL, NULL);
		Con_AddToTabList("out", partial, NULL, NULL);
	}
	else if (Cmd_Argc () == 3 && svs.maxclients == 1)
	{
		ED_CompleteFields(partial);
	}
	PR_SwitchQCVM (NULL);
}

/*
=============
ED_Count

For debugging
=============
*/
static void ED_Count (void)
{
	edict_t	*ent;
	int	i, active, models, solid, step;

	if (!sv.active)
		return;

	PR_SwitchQCVM(&sv.qcvm);
	active = models = solid = step = 0;
	for (i = 0; i < qcvm->num_edicts; i++)
	{
		ent = EDICT_NUM(i);
		if (ent->free)
			continue;
		active++;
		if (ent->v.solid)
			solid++;
		if (ent->v.model)
			models++;
		if (ent->v.movetype == MOVETYPE_STEP)
			step++;
	}

	Con_Printf ("num_edicts:%3i\n", qcvm->num_edicts);
	Con_Printf ("active    :%3i\n", active);
	Con_Printf ("view      :%3i\n", models);
	Con_Printf ("touch     :%3i\n", solid);
	Con_Printf ("step      :%3i\n", step);
	PR_SwitchQCVM(NULL);
}


/*
==============================================================================

ARCHIVING GLOBALS

FIXME: need to tag constants, doesn't really work
==============================================================================
*/

void ED_WriteSaveGlobals (savedata_t *save)
{
	ddef_t		*def;
	int			i;
	int			type;

	fprintf (save->file, "{\n");
	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		def = &qcvm->globaldefs[i];
		type = def->type;
		if ( !(def->type & DEF_SAVEGLOBAL) )
			continue;
		type &= ~DEF_SAVEGLOBAL;

		if (type != ev_string && type != ev_float && type != ev_ext_double && type != ev_ext_integer && type != ev_ext_uint32 && type != ev_ext_sint64 && type != ev_ext_uint64 && type != ev_entity)
			continue;

		fprintf (save->file, "\"%s\" ", PR_GetSaveString(save, def->s_name));
		fprintf (save->file, "\"%s\"\n", PR_UglySaveValueString(save, type, (eval_t *)&save->globals[def->ofs]));
	}
	fprintf (save->file, "}\n");
}

/*
=============
ED_NextTokenQuoted

True if the next token is a quoted string, so that a value such as "}abc"
is not mistaken for the closing brace of the block.
=============
*/
static qboolean ED_NextTokenQuoted (const char *data)
{
	if (!data)
		return false;
	while (*data && (unsigned char)*data <= ' ')
		data++;
	return *data == '\"';
}

/*
=============
ED_FindSaveGlobal

Like ED_FindGlobal, but prefers the global that savegames store: a function's
local can share its name and come first. Based on QRustyQuake by Cyan.
=============
*/
static ddef_t *ED_FindSaveGlobal (const char *name)
{
	ddef_t	*def, *first = NULL;
	int		i;

	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		def = &qcvm->globaldefs[i];
		if (strcmp (PR_GetString (def->s_name), name))
			continue;
		if (def->type & DEF_SAVEGLOBAL)
			return def;
		if (!first)
			first = def;
	}
	return first;
}

/*
=============
ED_ParseGlobals
=============
*/
const char *ED_ParseGlobals (const char *data, qboolean quiet_unknowns, qboolean escapedstrings)
{
	qboolean	quoted;
	char	keyname[64];
	ddef_t	*key;

	while (1)
	{
	// parse key
		data = escapedstrings ? COM_ParseEscapedQuotes (data) : COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
			Host_Error ("ED_ParseEntity: EOF without closing brace");

		q_strlcpy (keyname, com_token, sizeof(keyname));

	// parse value
		quoted = ED_NextTokenQuoted (data);
		data = escapedstrings ? COM_ParseEscapedQuotes (data) : COM_Parse (data);
		if (!data)
			Host_Error ("ED_ParseEntity: EOF without closing brace");

		if (!quoted && com_token[0] == '}')
			Host_Error ("ED_ParseEntity: closing brace without data");

		key = ED_FindSaveGlobal (keyname);
		if (!key)
		{
			if (quiet_unknowns)
				Con_DPrintf ("'%s' is not a global\n", keyname);
			else
				Con_Printf ("'%s' is not a global\n", keyname);
			continue;
		}

		if (!ED_ParseEpairEx ((void *)qcvm->globals, key, com_token, false, escapedstrings))
			Host_Error ("ED_ParseGlobals: parse error");
	}
	return data;
}

//============================================================================


/*
=============
ED_NewString
=============
*/
static string_t ED_NewString (const char *string)
{
	char	*new_p;
	int		i, l;
	string_t	num;

	l = strlen(string) + 1;
	num = PR_AllocString (l, &new_p);

	for (i = 0; i < l; i++)
	{
		// only \n and \\ are escapes, so paths like C:\Quake\maps stay intact
		if (string[i] == '\\' && (string[i+1] == 'n' || string[i+1] == '\\'))
		{
			i++;
			*new_p++ = (string[i] == 'n') ? '\n' : '\\';
		}
		else
			*new_p++ = string[i];
	}

	return num;
}
// copies the string as is, for values that were already decoded
static string_t ED_NewStringRaw (const char *string)
{
	char		*new_p;
	int			l = strlen(string) + 1;
	string_t	num = PR_AllocString (l, &new_p);

	memcpy (new_p, string, l);
	return num;
}

static void ED_RezoneString (string_t *ref, const char *str)
{
	char *buf;
	size_t len = strlen(str)+1;
	size_t id;

	if (*ref)
	{	//if the reference is already a zoned string then free it first.
		id = -1-*ref;
		if (id < qcvm->knownzonesize && (qcvm->knownzone[id>>3] & (1u<<(id&7))))
		{	//okay, it was zoned.
			qcvm->knownzone[id>>3] &= ~(1u<<(id&7));
			buf = (char*)PR_GetString(*ref);
			PR_ClearEngineString(*ref);
			Z_Free(buf);
		}
//		else
//			Con_Warning("ED_RezoneString: string wasn't strzoned\n");	//warnings would trigger from the default cvar value that autocvars are initialised with
	}

	buf = Z_Malloc(len);
	memcpy(buf, str, len);
	id = -1-(*ref = PR_SetEngineString(buf));
	//make sure its flagged as zoned so we can clean up properly after.
	if (id >= qcvm->knownzonesize)
	{
		qcvm->knownzonesize = (id+32)&~7;
		qcvm->knownzone = Z_Realloc(qcvm->knownzone, (qcvm->knownzonesize+7)>>3);
	}
	qcvm->knownzone[id>>3] |= 1u<<(id&7);
}

/*
=============
ED_ParseEval

Can parse either fields or globals
returns false if error
=============
*/
qboolean ED_ParseEpair (void *base, ddef_t *key, const char *s, qboolean zoned)
{
	return ED_ParseEpairEx (base, key, s, zoned, false);
}

// rawstrings: s is already the final string (an escaped savegame value that
// COM_ParseEscapedQuotes decoded), so skip ED_NewString's \n and \\ decoding
qboolean ED_ParseEpairEx (void *base, ddef_t *key, const char *s, qboolean zoned, qboolean rawstrings)
{
	int		i;
	char	string[128];
	ddef_t	*def;
	char	*v, *w;
	char	*end;
	void	*d;
	dfunction_t	*func;

	if (qcvm)
	{
		qcvm->pushcache_valid = false;
		PR_InvalidateFindField (qcvm, key->ofs);
	}
	d = (void *)((int *)base + key->ofs);

	switch (key->type & ~DEF_SAVEGLOBAL)
	{
	case ev_string:
		if (zoned)	//zoned version allows us to change the strings more freely
			ED_RezoneString((string_t *)d, s);
		else if (rawstrings)
			*(string_t *)d = ED_NewStringRaw(s);
		else
			*(string_t *)d = ED_NewString(s);
		break;

	case ev_float:
		*(float *)d = atof (s);
		break;
	case ev_ext_double:
		*(qcdouble_t *)d = atof (s);
		break;
	case ev_ext_integer:
		*(int32_t *)d = atoi (s);
		break;
	case ev_ext_uint32:
		*(uint32_t *)d = atoi (s);
		break;
	case ev_ext_sint64:
		*(qcsint64_t *)d = strtoll(s, NULL, 0);	//if longlong is 128bit then no real harm done for 64bit quantities...
		break;
	case ev_ext_uint64:
		*(qcuint64_t *)d = strtoull(s, NULL, 0);
		break;

	case ev_vector:
		q_strlcpy (string, s, sizeof(string));
		end = (char *)string + strlen(string);
		v = string;
		w = string;

		for (i = 0; i < 3 && (w <= end); i++) // ericw -- added (w <= end) check
		{
		// set v to the next space (or 0 byte), and change that char to a 0 byte
			while (*v && *v != ' ')
				v++;
			*v = 0;
			((float *)d)[i] = atof (w);
			w = v = v+1;
		}
		// ericw -- fill remaining elements to 0 in case we hit the end of string
		// before reading 3 floats.
		if (i < 3)
		{
			Con_DWarning ("Avoided reading garbage for \"%s\" \"%s\"\n", PR_GetString(key->s_name), s);
			for (; i < 3; i++)
				((float *)d)[i] = 0.0f;
		}
		break;

	case ev_entity:
		if (!strncmp(s, "entity ", 7))	//Spike: putentityfieldstring/etc should be able to cope with etos's weirdness.
			s += 7;
		*(int *)d = EDICT_TO_PROG(EDICT_NUM(atoi (s)));
		break;

	case ev_field:
		def = ED_FindField (s);
		if (!def)
		{
			//johnfitz -- HACK -- suppress error becuase fog/sky fields might not be mentioned in defs.qc
			if (strncmp(s, "sky", 3) && strcmp(s, "fog"))
				Con_DPrintf ("Can't find field %s\n", s);
			return false;
		}
		*(int *)d = G_INT(def->ofs);
		break;

	case ev_function:
		func = ED_FindFunction (s);
		if (!func)
		{
			Con_Printf ("Can't find function %s\n", s);
			return false;
		}
		*(func_t *)d = func - qcvm->functions;
		break;

	default:
		break;
	}
	return true;
}

/*
====================
ED_ParseEdict

Parses an edict out of the given string, returning the new position
ed should be a properly initialized empty edict.
Used for initial level load and for savegames.
====================
*/
static qboolean ED_IsWorldspawnAlphaKey (const char *keyname)
{
	return !strcmp(keyname, "wateralpha") ||
		!strcmp(keyname, "lavaalpha") ||
		!strcmp(keyname, "slimealpha") ||
		!strcmp(keyname, "telealpha");
}

static const char *ED_ParseEdictInternal(const char *data, edict_t *ent, qboolean strict, qboolean escapedstrings)
{
	qboolean	quoted;
	ddef_t		*key;
	char		keyname[256];
	qboolean	anglehack, init;
	int		n;

	init = false;

	// clear it
	if (ent != qcvm->edicts)	// hack
		memset (&ent->v, 0, qcvm->progs->entityfields * 4);
	ent->swimmonster_start_counted = false;

	// go through all the dictionary pairs
	while (1)
	{
		// parse key
		data = escapedstrings ? COM_ParseEscapedQuotes (data) : COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
		{
			if (strict)
				Host_Error ("ED_ParseEntity: EOF without closing brace");
			return NULL;
		}

		// anglehack is to allow QuakeEd to write single scalar angles
		// and allow them to be turned into vectors. (FIXME...)
		if (!strcmp(com_token, "angle"))
		{
			strcpy (com_token, "angles");
			anglehack = true;
		}
		else
			anglehack = false;

		// FIXME: change light to _light to get rid of this hack
		if (!strcmp(com_token, "light"))
			strcpy (com_token, "light_lev");	// hack for single light def

		q_strlcpy (keyname, com_token, sizeof(keyname));

		// another hack to fix keynames with trailing spaces
		n = strlen(keyname);
		while (n && keyname[n-1] == ' ')
		{
			keyname[n-1] = 0;
			n--;
		}

		// parse value
		// HACK: we allow truncation when reading the wad (or _wad) field,
		// otherwise maps using lots of wads with absolute paths
		// could cause a parse error
		quoted = ED_NextTokenQuoted (data);
		if (escapedstrings)
			data = COM_ParseEscapedQuotes (data);
		else
			data = COM_ParseEx (data, (!strcmp (keyname, "wad") || !strcmp (keyname, "_wad")) ? CPE_ALLOWTRUNC : CPE_NOTRUNC);
		if (!data)
		{
			if (strict)
				Host_Error ("ED_ParseEntity: EOF without closing brace");
			return NULL;
		}

		if (!quoted && com_token[0] == '}')
		{
			if (strict)
				Host_Error ("ED_ParseEntity: closing brace without data");
			return NULL;
		}

		init = true;

		// keynames with a leading underscore are used for utility comments,
		// and are immediately discarded by quake
		if (keyname[0] == '_')
		{
			//spike -- hacks to support func_illusionary with all sorts of mdls, and various particle effects
			if (qcvm == &sv.qcvm)
			{
				if (!strcmp(keyname, "_precache_model") && sv.state == ss_loading)
					SV_Precache_Model(PR_GetString(ED_NewString(com_token)));
				else if (!strcmp(keyname, "_precache_sound") && sv.state == ss_loading)
					SV_Precache_Sound(PR_GetString(ED_NewString(com_token)));
				else if (!strcmp(keyname, "_skyroom") && ent == sv.qcvm.edicts)
					SV_SetupSkyRoom(com_token);
			}
			//spike
			continue;
		}

		//johnfitz -- hack to support .alpha even when progs.dat doesn't know about it
		if (!strcmp(keyname, "alpha"))
			ent->alpha = ENTALPHA_ENCODE(Q_atof(com_token));
		//johnfitz

		//spike -- hacks to support func_illusionary/info_notnull with all sorts of mdls, and various particle effects
		if (!strcmp(keyname, "modelindex") && qcvm == &sv.qcvm && sv.state == ss_loading)
		{
			//"model" "progs/foobar.mdl"
			//"modelindex" "progs/foobar.mdl"
			//"mins" "-16 -16 -16"
			//"maxs" "16 16 16"
			char *e;
			strtol(com_token, &e, 0);
			if (e != com_token && *e)
				ent->v.modelindex = SV_Precache_Model(PR_GetString(ED_NewString(com_token)));
		}
		//spike

		key = ED_FindField (keyname);
		if (!key)
		{
#ifdef PSET_SCRIPT
			eval_t *val;
			if (!strcmp(keyname, "traileffect") && qcvm == &sv.qcvm && sv.state == ss_loading)
			{
				if ((val = GetEdictFieldValue(ent, qcvm->extfields.traileffectnum)))
					val->_float = PF_SV_ForceParticlePrecache(com_token);
			}
			else if (!strcmp(keyname, "emiteffect") && qcvm == &sv.qcvm && sv.state == ss_loading)
			{
				if ((val = GetEdictFieldValue(ent, qcvm->extfields.emiteffectnum)))
					val->_float = PF_SV_ForceParticlePrecache(com_token);
			}
			//johnfitz -- HACK -- suppress error becuase fog/sky/alpha fields might not be mentioned in defs.qc
			else
#endif
			if (!strcmp(keyname, "skyroom") && ent == sv.qcvm.edicts)
				SV_SetupSkyRoom(com_token); //*barf* mapper should have used a leading underscore. hack around their bugs.
			else if (strncmp(keyname, "sky", 3) && strcmp(keyname, "fog") && strcmp(keyname, "alpha") &&
				!(ent == qcvm->edicts && ED_IsWorldspawnAlphaKey(keyname)))
				Con_DPrintf ("\"%s\" is not a field\n", keyname); //johnfitz -- was Con_Printf
			continue;
		}

		if (anglehack)
		{
			char	temp[sizeof(com_token)];
			q_strlcpy (temp, com_token, sizeof(temp));
			q_snprintf (com_token, sizeof(com_token), "0 %s 0", temp);
		}

		if (!strict && (key->type & ~DEF_SAVEGLOBAL) == ev_entity)
		{
			const char *value = com_token;
			char *end;
			long num;
			if (!strncmp(value, "entity ", 7))
				value += 7;
			num = strtol(value, &end, 10);
			if (end == value || *end || num < 0 || num >= qcvm->num_edicts)
				return NULL;
		}
		if (!ED_ParseEpairEx ((void *)&ent->v, key, com_token, qcvm != &sv.qcvm, escapedstrings))
		{
			if (strict)
				Host_Error ("ED_ParseEdict: parse error");
			return NULL;
		}
	}

	if (!init)
		ent->free = true;

	return data;
}


const char *ED_ParseEdict (const char *data, edict_t *ent)
{
	return ED_ParseEdictInternal(data, ent, true, false);
}

// savegame edicts; escapedstrings when the save says its strings are escaped
const char *ED_ParseSaveEdict (const char *data, edict_t *ent, qboolean escapedstrings)
{
	return ED_ParseEdictInternal(data, ent, true, escapedstrings);
}

const char *ED_ParseEdictSafe(const char *data, edict_t *ent)
{
	return ED_ParseEdictInternal(data, ent, false, false);
}

/*
================
ED_LoadFromFile

The entities are directly placed in the array, rather than allocated with
ED_Alloc, because otherwise an error loading the map would have entity
number references out of order.

Creates a server's entity / program execution context by
parsing textual entity definitions out of an ent file.

Used for both fresh maps and savegame loads.  A fresh map would also need
to call ED_CallSpawnFunctions () to let the objects initialize themselves.
================
*/
static qboolean ED_IsCTFFlagClassname (const char *classname)
{
	return (!strcmp (classname, "item_flag_team1") ||
		!strcmp (classname, "item_flag_team2"));
}

typedef enum
{
	ed_ctf_flag_spawn_not_handled,
	ed_ctf_flag_spawned,
	ed_ctf_flag_inhibited
} ed_ctf_flag_spawn_result_t;

// Common CTF flag entities place their origin above the floor at flag-head height.
// Flag models need to drop to the stand; key fallback models already sit higher
// because of their smaller bbox, so they need no shift.
#define ED_CTF_FALLBACK_FLAG_Z_OFFSET 24.f

static const char * const ed_ctf_flag_models[] = {
	"progs/flag.mdl",
	"progs/ctfmodel.mdl",
	"progs/flag2.mdl",
	"progs/flag3.mdl"
};

static const char * const ed_ctf_key_models[][2] = {
	{ "progs/w_s_key.mdl", "progs/w_g_key.mdl" },
	{ "progs/m_s_key.mdl", "progs/m_g_key.mdl" },
	{ "progs/b_s_key.mdl", "progs/b_g_key.mdl" }
};

static const char *ED_FindCTFFlagModel (void)
{
	size_t i;

	for (i = 0; i < Q_COUNTOF(ed_ctf_flag_models); i++)
	{
		if (COM_FileExists (ed_ctf_flag_models[i], NULL))
			return ed_ctf_flag_models[i];
	}

	return NULL;
}

static const char *ED_FindCTFKeyModel (qboolean blue)
{
	enum { ctf_key_blue, ctf_key_red };
	size_t color = blue ? ctf_key_blue : ctf_key_red;
	size_t i;

	// Public CTF convention: item_flag_team2 (blue) uses silver keys,
	// and team1 (red) uses gold keys.
	for (i = 0; i < Q_COUNTOF(ed_ctf_key_models); i++)
	{
		if (COM_FileExists (ed_ctf_key_models[i][color], NULL))
			return ed_ctf_key_models[i][color];
	}

	return NULL;
}

static dfunction_t *ED_FindSpawnFunction (const char *classname, qboolean *prefixed)
{
	dfunction_t *func;

	func = ED_FindFunction (va ("spawnfunc_%s", classname));
	if (func)
	{
		if (prefixed)
			*prefixed = true;
		return func;
	}

	if (prefixed)
		*prefixed = false;
	return ED_FindFunction (classname);
}

static qboolean ED_SinglePlayerCTFFlagFallbackAllowed (const char *classname)
{
	return (svs.maxclients == 1 &&
		sv.showflags &&
		!deathmatch.value &&
		!coop.value &&
		ED_IsCTFFlagClassname (classname));
}

static qboolean ED_ShouldFallbackSinglePlayerCTFFlag (const char *classname, dfunction_t *func)
{
	return (!func && ED_SinglePlayerCTFFlagFallbackAllowed (classname));
}

static ed_ctf_flag_spawn_result_t ED_SpawnSinglePlayerCTFFlag (edict_t *ent, const char *classname)
{
	const char *modelname;
	qboolean blue;
	qboolean using_key_model = false;

	if (!ED_SinglePlayerCTFFlagFallbackAllowed (classname))
		return ed_ctf_flag_spawn_not_handled;

	blue = !strcmp (classname, "item_flag_team2");
	modelname = ED_FindCTFFlagModel ();
	if (!modelname)
	{
		modelname = ED_FindCTFKeyModel (blue);
		using_key_model = true;
		if (!modelname)
		{
			Con_Warning ("No CTF flag or key model for %s fallback\n", classname);
			ED_Free (ent);
			return ed_ctf_flag_inhibited;
		}
	}

	ent->v.model = PR_SetEngineString (modelname);
	PR_InvalidateFindEntvar (qcvm, model);
	// flag.mdl skin 0 is red and skin 1 is blue; key fallback models use skin 0.
	ent->v.skin = using_key_model ? 0 : (blue ? 1 : 0);
	ent->v.effects = (float)((int)ent->v.effects | (blue ? EF_BLUE : EF_RED));
	// Normal static baselines omit effects; this marker carries the fallback color there.
	ent->v.colormap = blue ? STATIC_COLORMAP_CTF_BLUE : STATIC_COLORMAP_CTF_RED;
	if (!using_key_model)
		ent->v.origin[2] -= ED_CTF_FALLBACK_FLAG_Z_OFFSET;

	PR_spawnfunc_misc_model (ent);
	return ed_ctf_flag_spawned;
}

void ED_LoadFromFile (const char *data)
{
	const char* classname; // woods #nomonsters (ironwail)
	dfunction_t	*func;
	edict_t		*ent = NULL;
	ed_ctf_flag_spawn_result_t ctf_flag_result;
	qboolean	prefixed_spawnfunc;
	int		inhibit = 0;
	int usingspawnfunc = 0;
	float old_total_monsters;

	pr_global_struct->time = qcvm->time;

	// parse ents
	while (1)
	{
		// parse the opening brace
		data = COM_Parse (data);
		if (!data)
			break;
		if (com_token[0] != '{')
			Host_Error ("ED_LoadFromFile: found %s when expecting {",com_token);

		if (!ent)
			ent = EDICT_NUM(0);
		else
			ent = ED_Alloc ();
		data = ED_ParseEdict (data, ent);
		classname = ent->v.classname ? PR_GetString (ent->v.classname) : "";
		prefixed_spawnfunc = false;
		func = ent->v.classname ? ED_FindSpawnFunction (classname, &prefixed_spawnfunc) : NULL;

		// remove things from different skill levels or deathmatch
		if (deathmatch.value)
		{
			if (((int)ent->v.spawnflags & SPAWNFLAG_NOT_DEATHMATCH))
			{
				ED_Free (ent);
				inhibit++;
				continue;
			}
		}
		else if (!ED_ShouldFallbackSinglePlayerCTFFlag (classname, func) &&
				((current_skill == 0 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_EASY))
				|| (current_skill == 1 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_MEDIUM))
				|| (current_skill >= 2 && ((int)ent->v.spawnflags & SPAWNFLAG_NOT_HARD))) )
		{
			ED_Free (ent);
			inhibit++;
			continue;
		}

//
// immediately call spawn function
//
		if (!ent->v.classname)
		{
			Con_SafePrintf ("No classname for:\n"); //johnfitz -- was Con_Printf
			ED_Print (ent);
			ED_Free (ent);
			continue;
		}

		if (sv.nomonsters && !Q_strncmp(classname, "monster_", 8))
		{
			ED_Free(ent);
			inhibit++;
			continue;
		}

		if (!func)
		{
			ctf_flag_result = ED_SpawnSinglePlayerCTFFlag (ent, classname);
			if (ctf_flag_result != ed_ctf_flag_spawn_not_handled)
			{
				if (ctf_flag_result == ed_ctf_flag_inhibited)
					inhibit++;
				continue;
			}
		}

	// call the spawn function
		//
		if (func)
		{
			if (prefixed_spawnfunc && !usingspawnfunc++)
				Con_DPrintf2 ("Using DP_SV_SPAWNFUNC_PREFIX\n");
		}
		else
		{
			const char *classname = PR_GetString(ent->v.classname);
			if (!strcmp(classname, "misc_model"))
				PR_spawnfunc_misc_model(ent);
			else if (!strcmp(classname, "misc_decal") || !strcmp(classname, "misc_emitter"))
				ED_Free(ent);	// client-side only (read from the client's own entity lump)
			else
			{
				Con_SafePrintf ("No spawn function for:\n"); //johnfitz -- was Con_Printf
				ED_Print (ent);
				ED_Free (ent);
			}
			continue;
		}

		SV_ReserveSignonSpace (512);

		old_total_monsters = pr_global_struct->total_monsters;
		pr_global_struct->self = EDICT_TO_PROG(ent);
		PR_ExecuteProgram (func - qcvm->functions);

		/* Vanilla QuakeC counts swim monsters here, then counts them again in swimmonster_start_go. */
		if (sv_gameplayfix_fishcount.value && !ent->free &&
		    pr_global_struct->total_monsters > old_total_monsters &&
		    !strcmp(PR_GetFunctionName(ent->v.think), "swimmonster_start_go"))
			ent->swimmonster_start_counted = true;
	}

	Con_DPrintf ("%i entities inhibited\n", inhibit);
}


#ifndef PR_SwitchQCVM
THREAD_LOCAL qcvm_t *qcvm;
THREAD_LOCAL globalvars_t	*pr_global_struct;
void PR_SwitchQCVM(qcvm_t *nvm)
{
	if (qcvm && nvm)
		Sys_Error("PR_SwitchQCVM: A qcvm was already active");
	qcvm = nvm;
	if (qcvm)
		pr_global_struct = (globalvars_t*)qcvm->globals;
	else
		pr_global_struct = NULL;
}
#endif

void PR_ClearProgs(qcvm_t *vm)
{
	qcvm_t *oldvm = qcvm;
	if (!vm->progs)
		return;	//wasn't loaded.
	qcvm = NULL;
	PR_SwitchQCVM(vm);
	PR_ShutdownExtensions();

	if (qcvm->knownstrings)
		Z_Free ((void *)qcvm->knownstrings);
	free(qcvm->pushcache);
	free(qcvm->pushcache_map);
	{
		int i;
		for (i = 0; i < qcvm->find_num_slots; i++)
		{
			free(qcvm->find_slots[i].buckets);
			free(qcvm->find_slots[i].next);
			free(qcvm->find_slots[i].hashes);
			free(qcvm->find_slots[i].dyn_edicts);
		}
	}
	free(qcvm->edicts); // ericw -- sv.edicts switched to use malloc()
	free(qcvm->savefield_words);
	free(qcvm->fieldindex.buckets);
	free(qcvm->functionindex.buckets);
	if (qcvm->fielddefs != (ddef_t *)((byte *)qcvm->progs + qcvm->progs->ofs_fielddefs))
		free(qcvm->fielddefs);
	free(qcvm->progs);	// spike -- pr_progs switched to use malloc (so menuqc doesn't end up stuck on the early hunk nor wiped on every map change)
	memset(qcvm, 0, sizeof(*qcvm));

	qcvm = NULL;
	PR_SwitchQCVM(oldvm);
}

static void PR_PatchOgreSmashState (void)
{
/*
	There is a common error in ogre_smash12 state which calls ai_charge() function without a parameter.
	The issue leads to a junk distance value passed to movetogoal() function.
	This may trigger occasional teleportation of an attacking ogre to a random location.

	Disassembly of ogre_smash12() from version 1.06.

	12407: STATE    5330(IMMEDIATE)58.0        7817(ogre_smash13)ogre_smash13()
	12408: CALL0    857(ai_charge)ai_charge()
	12409: DONE

	Disassembly of ogre_smash2() with a parameter set to zero.

	12351: STATE    5421(IMMEDIATE)48.0        7803(ogre_smash3)ogre_smash3()
	12352: STORE_V  213(FALSE)0.0              4(?)
	12353: CALL1    857(ai_charge)ai_charge()
	12354: DONE

	To fix this error, find appropriate code sequence within progs.dat,
	STORE_V 0.0 -> CALL1 ai_charge -> DONE, and replace CALL0 with GOTO to found sequence.
*/
	const dfunction_t *statefunc;
	const dfunction_t *chargefunc;
	const dfunction_t *probefunc;
	const dstatement_t *statement;
	const dstatement_t *endstatement;
	dstatement_t *patchstatement;
	const char *chargename;
	int entrypoint;
	int statementcount;
	int chargeoffset;
	int chargeindex;
	int firststatement;
	int sequencecounter;

	// Make sure that ogre_smash12() contains incorrect call to ai_charge()
	statefunc = ED_FindFunction("ogre_smash12");
	if (!statefunc)
		return;

	entrypoint = statefunc->first_statement;
	statementcount = qcvm->progs->numstatements;
	if (entrypoint < 0 || entrypoint + 3 >= statementcount)
		return;

	statement = &qcvm->statements[entrypoint];
	if (statement->op != OP_STATE)
		return;

	++statement;
	if (statement->op != OP_CALL0)
		return;

	chargeoffset = statement->a;
	if (chargeoffset < 0 || chargeoffset >= qcvm->progs->numglobals)
		return;

	chargeindex = ((const eval_t *)(&qcvm->globals[chargeoffset]))->function;
	if (chargeindex < 0 || chargeindex >= qcvm->progs->numfunctions)
		return;

	chargefunc = &qcvm->functions[chargeindex];
	chargename = PR_GetString(chargefunc->s_name);
	if (strcmp(chargename, "ai_charge") != 0)
		return;

	++statement;
	if (statement->op != OP_DONE)
		return;

	// Incorrect ai_charge() call detected, find proper code sequence to use it as GOTO destination
	endstatement = &qcvm->statements[statementcount - 2];
	probefunc = ED_FindFunction("ogre_smash2");  // most probable candidate
	firststatement = probefunc ? probefunc->first_statement + 1 : 0;
	if (firststatement < 0 || firststatement >= statementcount - 2)
		firststatement = 0;
	sequencecounter = 0;

	for (statement = &qcvm->statements[firststatement]; statement < endstatement; ++statement)
	{
		const int op = statement->op;

		switch (sequencecounter)
		{
		case 0:
			if ((op == OP_STORE_V || op == OP_STORE_F) && statement->b == 4)
			{
				const int valueoffset = statement->a;

				if (valueoffset >= 0 && valueoffset < qcvm->progs->numglobals)
				{
					const ddef_t *adef = ED_GlobalAtOfs(valueoffset);

					if (adef && adef->type == ev_float)
					{
						const eval_t *value = (const eval_t *)(&qcvm->globals[valueoffset]);

						if (value->_float == 0.0f)
							++sequencecounter;
					}
				}
			}
			break;

		case 1:
			if (op == OP_CALL1 && statement->a == chargeoffset)
				++sequencecounter;
			else
				sequencecounter = 0;
			break;

		case 2:
			if (op == OP_DONE)
				++sequencecounter;
			else
				sequencecounter = 0;
			break;

		default:
			Host_Error("Broken patch for ogre smash state");
			break;
		}

		if (sequencecounter == 3)
		{
			// Proper code sequence found, apply patch to ogre_smash12()
			patchstatement = &qcvm->statements[entrypoint + 1];
			patchstatement->op = OP_GOTO;
			patchstatement->a = statement - patchstatement - 2;  // point to start of found sequence

			Con_DPrintf("Patch for incorrect ogre smash state applied\n");
			break;
		}
	}
}

//makes sure extension fields are actually registered so they can be used for mappers without qc changes. eg so scale can be used.
static void PR_MergeEngineFieldDefs (void)
{
	struct {
		const char *fname;
		etype_t type;
		int newidx;
	} extrafields[] =
	{	//table of engine fields to add. we'll be using ED_FindFieldOffset for these later.
		//this is useful for fields that should be defined for mappers which are not defined by the mod.
		//future note: mutators will need to edit the mutator's globaldefs table too. remember to handle vectors and their 3 globals too.
		{"alpha",			ev_float},	//just because we can (though its already handled in a weird hacky way)
		{"scale",			ev_float},	//hurrah for being able to rescale entities.
		{"emiteffectnum",	ev_float},	//constantly emitting particles, even without moving.
		{"pvsflags",		ev_float},	//extra controls to enable/disable pvs checks on ents.
		{"traileffectnum",	ev_float},	//custom effect for trails
		//{"glow_size",		ev_float},	//deprecated particle trail rubbish
		//{"glow_color",	ev_float},	//deprecated particle trail rubbish
		{"tag_entity",		ev_float},	//for setattachment to not bug out when omitted.
		{"tag_index",		ev_float},	//for setattachment to not bug out when omitted.
		{"modelflags",		ev_float},	//deprecated rubbish to fill the high 8 bits of effects.
		//{"vw_index",		ev_float},	//modelindex2
		//{"pflags",		ev_float},	//for rtlights
		//{"drawflags",		ev_float},	//hexen2 compat
		//{"abslight",		ev_float},	//hexen2 compat
		{"colormod",		ev_vector},	//lighting tints
		//{"glowmod",		ev_vector},	//fullbright tints
		//{"fatness",		ev_float},	//bloated rendering...
		//{"gravitydir",	ev_vector},	//says which direction gravity should act for this ent...
		{"pmove_flags",		ev_float},	//if runstandardplayerphysics is to work, it needs somewhere to track a couple of flags.

	};
	int maxofs = qcvm->progs->entityfields;
	int maxdefs = qcvm->progs->numfielddefs;
	unsigned int j, a;

	//figure out where stuff goes
	for (j = 0; j < countof(extrafields); j++)
	{
		extrafields[j].newidx = ED_FindFieldOffset(extrafields[j].fname);
		if (extrafields[j].newidx < 0)
		{
			extrafields[j].newidx = maxofs;
			maxdefs++;
			if (extrafields[j].type == ev_vector)
				maxdefs+=3;
			maxofs+=type_size[extrafields[j].type];
		}
	}

	if (maxdefs != qcvm->progs->numfielddefs)
	{	//we now know how many entries we need to add...
		ddef_t *olddefs = qcvm->fielddefs;
		qcvm->fielddefs = malloc(maxdefs * sizeof(*qcvm->fielddefs));
		if (!qcvm->fielddefs)
			Sys_Error ("PR_MergeEngineFieldDefs: out of memory (%d defs)", maxdefs);
		memcpy(qcvm->fielddefs, olddefs, qcvm->progs->numfielddefs*sizeof(*qcvm->fielddefs));
		if (olddefs != (ddef_t *)((byte *)qcvm->progs + qcvm->progs->ofs_fielddefs))
			free(olddefs);

		//allocate the extra defs
		for (j = 0; j < countof(extrafields); j++)
		{
			if (extrafields[j].newidx >= qcvm->progs->entityfields && extrafields[j].newidx < maxofs)
			{	//looks like its new. make sure ED_FindField can find it.
				qcvm->fielddefs[qcvm->progs->numfielddefs].ofs = extrafields[j].newidx;
				qcvm->fielddefs[qcvm->progs->numfielddefs].type = extrafields[j].type;
				qcvm->fielddefs[qcvm->progs->numfielddefs].s_name = ED_NewString(extrafields[j].fname);
				qcvm->progs->numfielddefs++;

				if (extrafields[j].type == ev_vector)
				{	//vectors are weird and annoying.
					for (a = 0; a < 3; a++)
					{
						qcvm->fielddefs[qcvm->progs->numfielddefs].ofs = extrafields[j].newidx+a;
						qcvm->fielddefs[qcvm->progs->numfielddefs].type = ev_float;
						qcvm->fielddefs[qcvm->progs->numfielddefs].s_name = ED_NewString(va("%s_%c", extrafields[j].fname, 'x'+a));
						qcvm->progs->numfielddefs++;
					}
				}
			}
		}
		qcvm->progs->entityfields = maxofs;
	}
}

/*
===============
PR_LoadProgs
===============
*/
qboolean PR_LoadProgs (const char *filename, qboolean fatal, unsigned int needcrc, const builtin_t *builtins, size_t numbuiltins)
{
	int			i;

	PR_ClearProgs(qcvm);	//just in case.

	qcvm->progs = (dprograms_t *)COM_LoadMallocFile(filename, NULL);
	if (!qcvm->progs)
		return false;

	// OP_RETURN always copies 3 words, even for scalars, so returning one of the
	// last two globals reads past them. Globals are normally the file's last lump,
	// so give the buffer two zeroed spare words after it (as DarkPlaces 61a89c24).
	{
		size_t	padsize = 1 + 2 * sizeof(float);	// the loader's NUL plus the spare words
		byte	*padded = (byte *) realloc (qcvm->progs, (size_t)com_filesize + padsize);
		if (!padded)
			Sys_Error ("PR_LoadProgs: not enough memory for %s", filename);
		memset (padded + com_filesize, 0, padsize);
		qcvm->progs = (dprograms_t *)padded;
	}

	qcvm->progssize = com_filesize;
	CRC_Init (&qcvm->progscrc);
	for (i = 0; i < com_filesize; i++)
		CRC_ProcessByte (&qcvm->progscrc, ((byte *)qcvm->progs)[i]);
	qcvm->progshash = Com_BlockChecksum(qcvm->progs, com_filesize);

	// byte swap the header
	for (i = 0; i < (int) sizeof(*qcvm->progs) / 4; i++)
		((int *)qcvm->progs)[i] = LittleLong ( ((int *)qcvm->progs)[i] );

	if (qcvm->progs->version != PROG_VERSION)
	{
		if (fatal)
			Host_Error ("%s has wrong version number (%i should be %i)", filename, qcvm->progs->version, PROG_VERSION);
		else
		{
			Con_Warning("%s ABI set not supported\n", filename);
			qcvm->progs = NULL;
			return false;
		}
	}
	if (qcvm->progs->crc != needcrc)
	{
		if (fatal)
			Host_Error ("%s system vars have been modified, progdefs.h is out of date", filename);
		else
		{
			switch(qcvm->progs->crc)
			{
			case 22390:	//full csqc
				Con_Printf("%s - original csqc crc is not supported\n", filename);
				break;
			case 52195:	//dp csqc
				Con_Printf("%s - obsolete csqc is not supported\n", filename);
				break;
			case 54730:	//quakeworld
				Con_Printf("%s - quakeworld gamecode is not supported\n", filename);
				break;
			case 26940:	//prerelease
				Con_Printf("%s - prerelease gamecode is not supported\n", filename);
				break;
			case 32401:	//tenebrae
				Con_Printf("%s - tenebrae gamecode is not supported\n", filename);
				break;
			case 38488:	//hexen2 release
			case 26905:	//hexen2 mission pack
			case 14046: //hexen2 demo
				Con_Printf("%s - hexen2 gamecode is not supported\n", filename);
				break;
			//case 5927: //nq PROGHEADER_CRC as above. shouldn't happen, obviously.
			default:
				Con_Printf("%s system vars are not supported\n", filename);
				break;
			}
			qcvm->progs = NULL;
			return false;
		}
	}
	Con_DPrintf ("%s occupies %uK.\n", filename, (unsigned)(com_filesize/1024u));

	qcvm->functions = (dfunction_t *)((byte *)qcvm->progs + qcvm->progs->ofs_functions);
	qcvm->strings = (char *)qcvm->progs + qcvm->progs->ofs_strings;
	if (qcvm->progs->ofs_strings + qcvm->progs->numstrings >= com_filesize)
		Host_Error ("%s strings go past end of file\n", filename);

	qcvm->globaldefs = (ddef_t *)((byte *)qcvm->progs + qcvm->progs->ofs_globaldefs);
	qcvm->fielddefs = (ddef_t *)((byte *)qcvm->progs + qcvm->progs->ofs_fielddefs);
	qcvm->statements = (dstatement_t *)((byte *)qcvm->progs + qcvm->progs->ofs_statements);

	if (qcvm->progs->ofs_globals < 0 || qcvm->progs->numglobals < 0 ||
		(size_t)qcvm->progs->ofs_globals + (size_t)qcvm->progs->numglobals * 4 > (size_t)com_filesize)
		Host_Error ("%s globals go past end of file\n", filename);
	qcvm->globals = (float *)((byte *)qcvm->progs + qcvm->progs->ofs_globals);
	pr_global_struct = (globalvars_t*)qcvm->globals;

	qcvm->stringssize = qcvm->progs->numstrings;

	// byte swap the lumps
	for (i = 0; i < qcvm->progs->numstatements; i++)
	{
		qcvm->statements[i].op = LittleShort(qcvm->statements[i].op);
		qcvm->statements[i].a = LittleShort(qcvm->statements[i].a);
		qcvm->statements[i].b = LittleShort(qcvm->statements[i].b);
		qcvm->statements[i].c = LittleShort(qcvm->statements[i].c);
	}

	for (i = 0; i < qcvm->progs->numfunctions; i++)
	{
		qcvm->functions[i].first_statement = LittleLong (qcvm->functions[i].first_statement);
		qcvm->functions[i].parm_start = LittleLong (qcvm->functions[i].parm_start);
		qcvm->functions[i].s_name = LittleLong (qcvm->functions[i].s_name);
		qcvm->functions[i].s_file = LittleLong (qcvm->functions[i].s_file);
		qcvm->functions[i].numparms = LittleLong (qcvm->functions[i].numparms);
		qcvm->functions[i].locals = LittleLong (qcvm->functions[i].locals);
	}

	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		qcvm->globaldefs[i].type = LittleShort (qcvm->globaldefs[i].type);
		qcvm->globaldefs[i].ofs = LittleShort (qcvm->globaldefs[i].ofs);
		qcvm->globaldefs[i].s_name = LittleLong (qcvm->globaldefs[i].s_name);
	}

	for (i = 0; i < qcvm->progs->numfielddefs; i++)
	{
		qcvm->fielddefs[i].type = LittleShort (qcvm->fielddefs[i].type);
		if (qcvm->fielddefs[i].type & DEF_SAVEGLOBAL)
			Host_Error ("PR_LoadProgs: pr_fielddefs[i].type & DEF_SAVEGLOBAL");
		qcvm->fielddefs[i].ofs = LittleShort (qcvm->fielddefs[i].ofs);
		qcvm->fielddefs[i].s_name = LittleLong (qcvm->fielddefs[i].s_name);
	}

	for (i = 0; i < qcvm->progs->numglobals; i++)
		((int *)qcvm->globals)[i] = LittleLong (((int *)qcvm->globals)[i]);

	memcpy(qcvm->builtins, builtins, numbuiltins*sizeof(qcvm->builtins[0]));
	qcvm->numbuiltins = numbuiltins;

	//spike: detect extended fields from progs
	PR_MergeEngineFieldDefs();
	PR_BuildNameIndexes();
#define QCEXTFIELD(n,t) qcvm->extfields.n = ED_FindFieldOffset(#n);
	QCEXTFIELDS_ALL
	QCEXTFIELDS_GAME
	QCEXTFIELDS_CL
	QCEXTFIELDS_CS
	QCEXTFIELDS_SS
#undef QCEXTFIELD

	qcvm->edict_size = qcvm->progs->entityfields * 4 + sizeof(edict_t) - sizeof(entvars_t);
	// round off to next highest whole word address (esp for Alpha)
	// this ensures that pointers in the engine data area are always
	// properly aligned
	qcvm->edict_size += sizeof(void *) - 1;
	qcvm->edict_size &= ~(sizeof(void *) - 1);

	PR_SetEngineString("");
	PR_EnableExtensions(qcvm->globaldefs);
	PR_PatchOgreSmashState();

	if (qcvm == &sv.qcvm && qcvm->progs->numfielddefs > 0)
	{
		qcvm->savefield_words = calloc(qcvm->progs->numfielddefs, sizeof(*qcvm->savefield_words));
		if (!qcvm->savefield_words)
			Sys_Error ("PR_LoadProgs: out of memory for save field sizes");
		for (i = 1; i < qcvm->progs->numfielddefs; i++)
			qcvm->savefield_words[i] = ED_RelevantFieldWords(&qcvm->fielddefs[i]);
	}

	return true;
}

/*
===============
ED_Nomonsters_f -- // woods #nomonsters (ironwail)
===============
*/
static void ED_Nomonsters_f(cvar_t* cvar)
{
	if (cvar->value)
		Con_Warning("\"%s\" can break gameplay.\n", cvar->name);
}

/*
===============
PR_Init
===============
*/
void PR_Init (void)
{
	cmd_function_t *cmd;

	Cmd_AddCommand ("edict", ED_PrintEdict_f);
	cmd = Cmd_FindCommand ("edict"); // boot-time Cmd_AddCommand returns NULL
	if (cmd)
		cmd->completion = ED_Command_Completion_f; // woods #iwtabcomplete
	Cmd_AddCommand ("edicts", ED_PrintEdicts);
	Cmd_AddCommand ("edictcount", ED_Count);
	Cmd_AddCommand ("edictfind", ED_FindEdicts_f);
	Cmd_AddCommand ("edictlinks", ED_EntityLinks_f);
	Cmd_AddCommand ("profile", PR_Profile_f);
	Cmd_AddCommand ("disassemble", PR_Disassemble_f);
	cmd = Cmd_FindCommand("edictfind");
	if (cmd)
		cmd->completion = ED_Command_Completion_f;
	cmd = Cmd_FindCommand("edictlinks");
	if (cmd)
		cmd->completion = ED_Command_Completion_f;
	cmd = Cmd_FindCommand("disassemble");
	if (cmd)
		cmd->completion = ED_Command_Completion_f;
	Cmd_AddCommand ("pr_dumpplatform", PR_DumpPlatform_f);
	Cvar_RegisterVariable (&nomonsters);
	Cvar_SetCallback (&nomonsters, ED_Nomonsters_f); // woods #nomonsters (ironwail)
	Cvar_RegisterVariable (&showflags);
	Cvar_RegisterVariable (&gamecfg);
	Cvar_RegisterVariable (&scratch1);
	Cvar_RegisterVariable (&scratch2);
	Cvar_RegisterVariable (&scratch3);
	Cvar_RegisterVariable (&scratch4);
	Cvar_RegisterVariable (&savedgamecfg);
	Cvar_RegisterVariable (&saved1);
	Cvar_RegisterVariable (&saved2);
	Cvar_RegisterVariable (&saved3);
	Cvar_RegisterVariable (&saved4);

	PR_InitExtensions();
}


edict_t *EDICT_NUM(int n)
{
	if (n < 0 || n >= qcvm->max_edicts)
		Host_Error ("EDICT_NUM: bad number %i", n);
	return (edict_t *)((byte *)qcvm->edicts + (n)*qcvm->edict_size);
}

int NUM_FOR_EDICT(edict_t *e)
{
	int		b;

	b = (byte *)e - (byte *)qcvm->edicts;
	b = b / qcvm->edict_size;

	if (b < 0 || b >= qcvm->num_edicts)
		Host_Error ("NUM_FOR_EDICT: bad pointer");
	return b;
}

int SAVE_NUM_FOR_EDICT (savedata_t *save, edict_t *e)
{
	ptrdiff_t	ofs;
	int			b;

	ofs = (byte *)e - (byte *)save->edicts;
	if (ofs < 0 || ofs % qcvm->edict_size)
	{
		SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
		return 0;
	}

	b = ofs / qcvm->edict_size;
	if (b < 0 || b >= save->num_edicts)
	{
		SDL_CompareAndSwapAtomicInt (&save->abort, 0, -1);
		return 0;
	}

	return b;
}

//===========================================================================


#define	PR_STRING_ALLOCSLOTS	256

static void PR_AllocStringSlots (void)
{
	qcvm->maxknownstrings += PR_STRING_ALLOCSLOTS;
	Con_DPrintf2("PR_AllocStringSlots: realloc'ing for %d slots\n", qcvm->maxknownstrings);
	qcvm->knownstrings = (const char **) Z_Realloc ((void *)qcvm->knownstrings, qcvm->maxknownstrings * sizeof(char *));
}

const char *PR_GetString (int num)
{
	if (num >= 0 && num < qcvm->stringssize)
		return qcvm->strings + num;
	else if (num < 0 && num >= -qcvm->numknownstrings)
	{
		if (!qcvm->knownstrings[-1 - num])
		{
			Host_Error ("PR_GetString: attempt to get a non-existant string %d\n", num);
			return "";
		}
		return qcvm->knownstrings[-1 - num];
	}
	else
	{
		return qcvm->strings;
		Host_Error("PR_GetString: invalid string offset %d\n", num);
		return "";
	}
}

void PR_ClearEngineString(int num)
{
	if (num < 0 && num >= -qcvm->numknownstrings)
	{
		num = -1 - num;
		qcvm->knownstrings[num] = NULL;
		if (qcvm->freeknownstrings > num)
			qcvm->freeknownstrings = num;
		PR_InvalidateFindCache (qcvm);
	}
}

int PR_SetEngineString (const char *s)
{
	int		i;

	if (!s)
		return 0;
#if 0	/* can't: sv.model_precache & sv.sound_precache points to pr_strings */
	if (s >= qcvm->strings && s <= qcvm->strings + qcvm->stringssize)
		Host_Error("PR_SetEngineString: \"%s\" in pr_strings area\n", s);
#else
	if (s >= qcvm->strings && s <= qcvm->strings + qcvm->stringssize - 2)
		return (int)(s - qcvm->strings);
#endif
	for (i = 0; i < qcvm->numknownstrings; i++)
	{
		if (qcvm->knownstrings[i] == s)
			return -1 - i;
	}
	// new unknown engine string
	//Con_DPrintf ("PR_SetEngineString: new engine string %p\n", s);
	for (i = qcvm->freeknownstrings; ; i++)
	{
		if (i < qcvm->numknownstrings)
		{
			if (qcvm->knownstrings[i])
				continue;
		}
		else
		{
			if (i >= qcvm->maxknownstrings)
				PR_AllocStringSlots();
			qcvm->numknownstrings++;
		}
		break;
	}
	qcvm->freeknownstrings = i+1;
	qcvm->knownstrings[i] = s;
	return -1 - i;
}

int PR_AllocString (int size, char **ptr)
{
	int		i;

	if (!size)
		return 0;
	for (i = qcvm->freeknownstrings; ; i++)
	{
		if (i < qcvm->numknownstrings)
		{
			if (qcvm->knownstrings[i])
				continue;
		}
		else
		{
			if (i >= qcvm->maxknownstrings)
				PR_AllocStringSlots();
			qcvm->numknownstrings++;
		}
		break;
	}
	qcvm->freeknownstrings = i+1;
	qcvm->knownstrings[i] = (char *)Hunk_AllocName(size, "string");
	if (ptr)
		*ptr = (char *) qcvm->knownstrings[i];
	return -1 - i;
}

//===========================================================================

static qboolean PR_IsValidSaveString (const char *p)
{
	return p != NULL;
}

static size_t SaveData_MultiplySize (size_t count, size_t size)
{
	if (count && size > (size_t)-1 / count)
		Sys_Error ("SaveData_Fill: snapshot size overflow");
	return count * size;
}

static void SaveData_AddBufferSize (size_t *size, size_t add)
{
	if (add > (size_t)-1 - *size)
		Sys_Error ("SaveData_Fill: snapshot size overflow");
	*size += add;
}

static void SaveData_AddStringSize (size_t *size, const char *str)
{
	if (str)
		SaveData_AddBufferSize (size, strlen(str) + 1);
}

static size_t SaveData_AlignOffset (size_t ofs)
{
	size_t align = sizeof(void *) - 1;
	return (ofs + align) & ~align;
}

static void SaveData_CheckBufferSpace (savedata_t *save, size_t ofs, size_t len)
{
	if (ofs > save->buffersize || len > save->buffersize - ofs)
		Sys_Error ("SaveData_Fill: snapshot buffer overflow (%" SDL_PRIu64 " + %" SDL_PRIu64 " > %" SDL_PRIu64 ")",
			(uint64_t) ofs, (uint64_t) len, (uint64_t) save->buffersize);
}

static const char *SaveData_CopyString (savedata_t *save, size_t *ofs, const char *str)
{
	char	*dst;
	size_t	len;

	if (!str)
		return NULL;

	len = strlen(str) + 1;
	SaveData_CheckBufferSpace (save, *ofs, len);
	dst = (char *)save->buffer + *ofs;
	memcpy (dst, str, len);
	*ofs += len;
	return dst;
}

void SaveData_Init (savedata_t *save)
{
	memset (save, 0, sizeof (*save));
	save->buffersize = 48 * 1024 * 1024; // ad_sepulcher needs roughly 32 MB
	save->buffer = (byte *) malloc (save->buffersize);
	if (!save->buffer)
		Sys_Error ("SaveData_Init: couldn't allocate %" SDL_PRIu64 " bytes", (uint64_t) save->buffersize);
}

void SaveData_Clear (savedata_t *save)
{
	if (save->file)
		fclose (save->file);
	free (save->buffer);
	memset (save, 0, sizeof (*save));
}

void SaveData_Fill (savedata_t *save)
{
	int		i;
	size_t	ofs, size;
	size_t	knownstrings_size, globals_size, edicts_size;

	if (NUM_TOTAL_SPAWN_PARMS > SAVEDATA_SPAWN_PARMS)
		Sys_Error ("SaveData_Fill: %d spawn parms exceed snapshot capacity %d", NUM_TOTAL_SPAWN_PARMS, SAVEDATA_SPAWN_PARMS);

	Host_SavegameComment (save->comment);

	q_strlcpy (save->mapname, sv.name, sizeof (save->mapname));
	memset (save->spawn_parms, 0, sizeof (save->spawn_parms));
	for (i = 0; i < NUM_TOTAL_SPAWN_PARMS; i++)
		save->spawn_parms[i] = svs.clients->spawn_parms[i];
	save->skill = current_skill;
	save->next_skill = (int) CLAMP (0.f, skill.value + 0.5f, 3.f);
	save->time = qcvm->time;
	save->serverflags = svs.serverflags;
	save->coop = coop.value;
	save->deathmatch = deathmatch.value;

	knownstrings_size = SaveData_MultiplySize ((size_t) qcvm->numknownstrings, sizeof (*save->knownstrings));
	globals_size = SaveData_MultiplySize ((size_t) qcvm->progs->numglobals, sizeof (*save->globals));
	edicts_size = SaveData_MultiplySize ((size_t) qcvm->edict_size, (size_t) qcvm->num_edicts);

	size = knownstrings_size;
	SaveData_AddBufferSize (&size, globals_size);
	SaveData_AddBufferSize (&size, sizeof(void *) - 1);
	SaveData_AddBufferSize (&size, edicts_size);

	for (i = 0; i < MAX_LIGHTSTYLES; i++)
		SaveData_AddStringSize (&size, sv.lightstyles[i]);
	for (i = 0; i < MAX_MODELS; i++)
		SaveData_AddStringSize (&size, sv.model_precache[i]);
	for (i = 0; i < MAX_SOUNDS; i++)
		SaveData_AddStringSize (&size, sv.sound_precache[i]);
	for (i = 0; i < MAX_PARTICLETYPES; i++)
		SaveData_AddStringSize (&size, sv.particle_precache[i]);

	for (i = 0; i < qcvm->numknownstrings; i++)
	{
		const char *str = qcvm->knownstrings[i];
		if (PR_IsValidSaveString (str))
			SaveData_AddStringSize (&size, str);
	}

	if (size > save->buffersize)
	{
		save->buffersize = size;
		SaveData_AddBufferSize (&save->buffersize, size / 2);
		save->buffer = (byte *) realloc (save->buffer, save->buffersize);
		if (!save->buffer)
			Sys_Error ("SaveData_Fill: failed to allocate %" SDL_PRIu64 " bytes", (uint64_t) save->buffersize);
	}

	ofs = 0;

	SaveData_CheckBufferSpace (save, ofs, knownstrings_size);
	save->knownstrings = (const char **) (save->buffer + ofs);
	ofs += knownstrings_size;
	save->numknownstrings = qcvm->numknownstrings;

	SaveData_CheckBufferSpace (save, ofs, globals_size);
	save->globals = (float *) (save->buffer + ofs);
	ofs += globals_size;
	memcpy (save->globals, qcvm->globals, globals_size);

	ofs = SaveData_AlignOffset (ofs);
	SaveData_CheckBufferSpace (save, ofs, edicts_size);
	save->edicts = (edict_t *) (save->buffer + ofs);
	ofs += edicts_size;
	memcpy (save->edicts, qcvm->edicts, edicts_size);
	save->num_edicts = qcvm->num_edicts;

	for (i = 0; i < MAX_LIGHTSTYLES; i++)
		save->lightstyles[i] = SaveData_CopyString (save, &ofs, sv.lightstyles[i]);
	for (i = 0; i < MAX_MODELS; i++)
		save->model_precache[i] = SaveData_CopyString (save, &ofs, sv.model_precache[i]);
	for (i = 0; i < MAX_SOUNDS; i++)
		save->sound_precache[i] = SaveData_CopyString (save, &ofs, sv.sound_precache[i]);
	for (i = 0; i < MAX_PARTICLETYPES; i++)
		save->particle_precache[i] = SaveData_CopyString (save, &ofs, sv.particle_precache[i]);

	for (i = 0; i < qcvm->numknownstrings; i++)
	{
		const char *str = qcvm->knownstrings[i];
		if (PR_IsValidSaveString (str))
			save->knownstrings[i] = SaveData_CopyString (save, &ofs, str);
		else
			save->knownstrings[i] = NULL;
	}
}

void SaveData_WriteHeader (savedata_t *save)
{
	int		i;
	char	num[64];

	fprintf (save->file, "%i\n", SAVEGAME_VERSION);
	fprintf (save->file, "%s\n", save->comment);

	for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
	{
		PR_FormatSaveFloat (num, sizeof (num), save->spawn_parms[i]);
		fprintf (save->file, "%s\n", num);
	}

	fprintf (save->file, "%d\n", save->skill);
	fprintf (save->file, "%s\n", save->mapname);
	PR_FormatSaveDouble (num, sizeof (num), save->time);
	fprintf (save->file, "%s\n", num);

	// an empty line would be skipped on load and shift the styles after it, so
	// unset styles are "m" here and cleared again by the extended block
	for (i = 0; i < MAX_LIGHTSTYLES_VANILLA; i++)
		fprintf (save->file, "%s\n", save->lightstyles[i] && *save->lightstyles[i] ? save->lightstyles[i] : "m");

	ED_WriteSaveGlobals (save);
}
