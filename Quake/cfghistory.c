/*
Copyright (C) 2026 QSS-M contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#include "quakedef.h"
#include "q_ctype.h"
#include "cfgfile.h"
#include "cfghistory.h"

#define CFGHISTORY_MAX_FILE_SIZE	(4 * 1024 * 1024)

typedef struct
{
	cfgsettingtype_t	type;
	const char			*name;
	const char			*value;
	int					line;	// keeps the last of several settings, as exec does
	qboolean			seta;
	qboolean			live;	// alias that exists right now
} cfgsetting_t;

typedef struct
{
	char			*text;		// names and values point into this
	cfgsetting_t	*settings;	// vector, sorted by type and name
	qboolean		unbindall;
	qboolean		unaliasall;
} cfgsnapshot_t;

typedef struct
{
	char			path[MAX_OSPATH];
	SDL_AtomicInt	status;		// the rest is only valid once this isn't PENDING
	cfgchange_t		*changes;
	int				older;
} cfghistoryentry_t;

static struct
{
	cfghistoryentry_t	*entries;
	int					count;
	SDL_Thread			*thread;
	SDL_AtomicInt		cancel;
	SDL_AtomicInt		progress;
	qboolean			stale;		// a backup may have been written since
	qboolean			stopped;	// CfgHistory_Stop ran since the last start
} cfghistory;

/*
==============================================================================

	PARSING

	Runs on the worker too, so no com_token, cvar or bind lookups here.

==============================================================================
*/

static char *CfgHistory_CopyString (const char *str)
{
	size_t len = strlen (str) + 1;
	char *copy = (char *) malloc (len);
	if (!copy)
		Sys_Error ("CfgHistory_CopyString: out of memory");
	memcpy (copy, str, len);
	return copy;
}

// Returns the next token of the current command, terminated in place, or NULL
// at the end of the command. *ended is set if the token ran up to the end.
static char *CfgHistory_Token (char **cursor, qboolean *ended)
{
	char *p = *cursor, *start;

	if (*ended)
		return NULL;

	for (;;)
	{
		while (*p && *p != '\n' && (unsigned char) *p <= ' ')
			p++;
		if (p[0] == '/' && p[1] == '/')
		{
			while (*p && *p != '\n')
				p++;
		}
		else if (p[0] == '/' && p[1] == '*')
		{
			// commands are split into lines first, so this can't span them
			p += 2;
			while (*p && *p != '\n' && !(p[0] == '*' && p[1] == '/'))
				p++;
			if (*p == '*')
				p += 2;
			continue;
		}
		break;
	}

	if (!*p || *p == '\n' || *p == ';')
	{
		if (*p)
			p++;
		*cursor = p;
		*ended = true;
		return NULL;
	}

	if (*p == '\"')
	{
		start = ++p;
		while (*p && *p != '\"' && *p != '\n')
			p++;
	}
	else
	{
		start = p;
		while ((unsigned char) *p > ' ' && *p != ';')
			p++;
	}

	*ended = (!*p || *p == '\n' || *p == ';');
	if (*p)
		*p++ = 0;
	*cursor = p;
	return start;
}

static int CfgHistory_CompareKeys (const cfgsetting_t *a, const cfgsetting_t *b)
{
	if (a->type != b->type)
		return a->type < b->type ? -1 : 1;
	// key names aren't case-sensitive, cvar and alias names are
	return a->type == CFGSETTING_BIND ? q_strcasecmp (a->name, b->name) : strcmp (a->name, b->name);
}

static int CfgHistory_SortSettings (const void *a, const void *b)
{
	const cfgsetting_t *sa = (const cfgsetting_t *) a, *sb = (const cfgsetting_t *) b;
	int order = CfgHistory_CompareKeys (sa, sb);
	return order ? order : sa->line - sb->line;
}

static void CfgHistory_FreeSnapshot (cfgsnapshot_t *snap)
{
	free (snap->text);
	VEC_FREE (snap->settings);
	memset (snap, 0, sizeof (*snap));
}

// Some keys have a name besides the character Key_KeynumToString gives them.
static void CfgHistory_PlainKeyName (char *name)
{
	char c = !q_strcasecmp (name, "SEMICOLON") ? ';' : !q_strcasecmp (name, "BACKQUOTE") ? '`' :
		!q_strcasecmp (name, "TILDE") ? '~' : 0;

	if (c)
	{
		name[0] = c;
		name[1] = 0;
	}
}

static void CfgHistory_ParseCommand (cfgsnapshot_t *snap, char **cursor, int line)
{
	cfgsetting_t	s;
	qboolean		ended = false;
	char			*name, *value, *map = NULL;

	memset (&s, 0, sizeof (s));
	s.line = line;
	s.type = CFGSETTING_CVAR;

	name = CfgHistory_Token (cursor, &ended);
	if (!name)
		return;

	if (!q_strcasecmp (name, "unbindall"))
		snap->unbindall = true;
	else if (!q_strcasecmp (name, "unaliasall"))
		snap->unaliasall = true;
	else if (!q_strcasecmp (name, "bind"))
	{
		s.type = CFGSETTING_BIND;
		name = CfgHistory_Token (cursor, &ended);
	}
	else if (!q_strcasecmp (name, "in_bind"))
	{
		s.type = CFGSETTING_BIND;
		map = CfgHistory_Token (cursor, &ended);
		name = CfgHistory_Token (cursor, &ended);
	}
	else if (!q_strcasecmp (name, "alias"))
	{
		s.type = CFGSETTING_ALIAS;
		name = CfgHistory_Token (cursor, &ended);
	}
	else if (!q_strcasecmp (name, "seta") || !q_strcasecmp (name, "set"))
	{
		s.seta = true;
		name = CfgHistory_Token (cursor, &ended);
	}

	value = CfgHistory_Token (cursor, &ended);
	if (name && *name && value)
	{
		if (s.type == CFGSETTING_BIND)
			CfgHistory_PlainKeyName (name);
		if (map && strcmp (map, "0"))
		{
			// the tokens are in order in the same buffer, so "<map> <key>" fits over them
			size_t maplen = strlen (map), namelen = strlen (name);
			map[maplen] = ' ';
			memmove (map + maplen + 1, name, namelen + 1);
			name = map;
		}
		s.name = name;
		s.value = value;
		VEC_PUSH (snap->settings, s);
	}

	// skip whatever is left of the command
	while (!ended)
		CfgHistory_Token (cursor, &ended);
}

static qboolean CfgHistory_LoadSnapshot (const char *path, cfgsnapshot_t *snap)
{
	FILE	*f;
	long	size;
	char	*cursor;
	int		line = 0, i, out;

	memset (snap, 0, sizeof (*snap));

	f = fopen (path, "rb");
	if (!f)
		return false;
	if (fseek (f, 0, SEEK_END) != 0 || (size = ftell (f)) <= 0 || size > CFGHISTORY_MAX_FILE_SIZE ||
		fseek (f, 0, SEEK_SET) != 0 || !(snap->text = (char *) malloc ((size_t) size + 1)))
	{
		fclose (f);
		return false;
	}
	if (fread (snap->text, 1, (size_t) size, f) != (size_t) size)
	{
		fclose (f);
		CfgHistory_FreeSnapshot (snap);
		return false;
	}
	fclose (f);
	snap->text[size] = 0;

	for (cursor = snap->text; *cursor; )
		CfgHistory_ParseCommand (snap, &cursor, line++);

	if (!VEC_SIZE (snap->settings))
	{
		CfgHistory_FreeSnapshot (snap);
		return false;
	}

	qsort (snap->settings, VEC_SIZE (snap->settings), sizeof (snap->settings[0]), CfgHistory_SortSettings);
	for (i = out = 0; i < (int) VEC_SIZE (snap->settings); i++)
	{
		if (out && !CfgHistory_CompareKeys (&snap->settings[out - 1], &snap->settings[i]))
			out--;
		snap->settings[out++] = snap->settings[i];
	}
	VEC_POP_N (snap->settings, VEC_SIZE (snap->settings) - out);
	return true;
}

/*
==============================================================================

	COMPARING

==============================================================================
*/

static qboolean CfgHistory_IsMinor (cfgsettingtype_t type, const char *name)
{
	static const char *const minor[] =
	{
		"topcolor", "bottomcolor", "_cl_color", "volume", "bgmvolume",
		"vid_width", "vid_height", "vid_fullscreen", "vid_desktopfullscreen", "vid_refreshrate", "vid_bpp",
		"scr_menuscale", "scr_sbarscale", "scr_conscale", "scr_conwidth", "scr_crosshairscale",
	};
	int i;

	if (type != CFGSETTING_CVAR)
		return false;
	for (i = 0; i < (int) Q_COUNTOF (minor); i++)
		if (!strcmp (name, minor[i]))
			return true;
	return false;
}

static qboolean CfgHistory_PlainNumber (const char *str, double *out)
{
	const char *p = str;
	char *end;

	if (*p == '-')
		p++;
	if (p[0] == '0' && q_isdigit (p[1]))
		return false;	// "007" is more likely a name than a number
	if (!*p || strspn (p, "0123456789.") != strlen (p))
		return false;
	*out = strtod (str, &end);
	return !*end;
}

// Engine versions differ in how they print numbers: 1 and 1.0 are no change.
static qboolean CfgHistory_SameValue (cfgsettingtype_t type, const char *a, const char *b)
{
	double na, nb;

	if (!strcmp (a, b))
		return true;
	return type == CFGSETTING_CVAR && CfgHistory_PlainNumber (a, &na) &&
		CfgHistory_PlainNumber (b, &nb) && na == nb;
}

static void CfgHistory_AddChange (cfgchange_t **changes, cfgsettingtype_t type, const char *name,
	const char *oldvalue, const char *newvalue, qboolean seta)
{
	cfgchange_t c;

	c.type = type;
	c.name = CfgHistory_CopyString (name);
	c.oldvalue = oldvalue ? CfgHistory_CopyString (oldvalue) : NULL;
	c.newvalue = newvalue ? CfgHistory_CopyString (newvalue) : NULL;
	c.minor = CfgHistory_IsMinor (type, name);
	c.seta = seta;
	VEC_PUSH (*changes, c);
}

void CfgHistory_FreeChanges (cfgchange_t **changes)
{
	int i;

	for (i = 0; i < (int) VEC_SIZE (*changes); i++)
	{
		free ((*changes)[i].name);
		free ((*changes)[i].oldvalue);
		free ((*changes)[i].newvalue);
	}
	VEC_FREE (*changes);
	*changes = NULL;
}

static int CfgHistory_SortChanges (const void *a, const void *b)
{
	const cfgchange_t *ca = (const cfgchange_t *) a, *cb = (const cfgchange_t *) b;
	int order;

	if (ca->minor != cb->minor)
		return ca->minor ? 1 : -1;
	if (ca->type != cb->type)
		return ca->type < cb->type ? -1 : 1;
	order = q_strcasecmp (ca->name, cb->name);
	return order ? order : strcmp (ca->name, cb->name);
}

static void CfgHistory_FinishChanges (cfgchange_t *changes)
{
	if (VEC_SIZE (changes) > 1)
		qsort (changes, VEC_SIZE (changes), sizeof (changes[0]), CfgHistory_SortChanges);
}

static cfgchange_t *CfgHistory_Compare (const cfgsnapshot_t *older, const cfgsnapshot_t *newer)
{
	cfgchange_t	*changes = NULL;
	int			i = 0, j = 0;
	int			numold = (int) VEC_SIZE (older->settings), numnew = (int) VEC_SIZE (newer->settings);

	while (i < numold || j < numnew)
	{
		const cfgsetting_t *o = i < numold ? &older->settings[i] : NULL;
		const cfgsetting_t *n = j < numnew ? &newer->settings[j] : NULL;
		int order = !o ? 1 : !n ? -1 : CfgHistory_CompareKeys (o, n);

		if (order < 0)
		{
			CfgHistory_AddChange (&changes, o->type, o->name, o->value, NULL, o->seta);
			i++;
		}
		else if (order > 0)
		{
			CfgHistory_AddChange (&changes, n->type, n->name, NULL, n->value, n->seta);
			j++;
		}
		else
		{
			if (!CfgHistory_SameValue (o->type, o->value, n->value))
				CfgHistory_AddChange (&changes, n->type, n->name, o->value, n->value, n->seta);
			i++;
			j++;
		}
	}

	CfgHistory_FinishChanges (changes);
	return changes;
}

/*
==============================================================================

	WORKER

==============================================================================
*/

static int SDLCALL CfgHistory_Worker (void *unused)
{
	cfgsnapshot_t	newer, older;
	int				i, current = -1;

	memset (&newer, 0, sizeof (newer));
	for (i = 0; i < cfghistory.count && !SDL_GetAtomicInt (&cfghistory.cancel); i++)
	{
		if (!CfgHistory_LoadSnapshot (cfghistory.entries[i].path, &older))
			SDL_SetAtomicInt (&cfghistory.entries[i].status, CFGHISTORY_UNREADABLE);
		else
		{
			if (current >= 0)
			{
				cfghistoryentry_t *e = &cfghistory.entries[current];
				e->changes = CfgHistory_Compare (&older, &newer);
				e->older = i;
				SDL_SetAtomicInt (&e->status, CFGHISTORY_READY);
			}
			CfgHistory_FreeSnapshot (&newer);
			newer = older;
			current = i;
		}
		SDL_SetAtomicInt (&cfghistory.progress, i + 1);
	}
	if (i == cfghistory.count && current >= 0)
		SDL_SetAtomicInt (&cfghistory.entries[current].status, CFGHISTORY_OLDEST);
	CfgHistory_FreeSnapshot (&newer);
	return 0;
}

void CfgHistory_Stop (void)
{
	cfghistory.stale = cfghistory.stopped = true;
	if (!cfghistory.thread)
		return;
	SDL_SetAtomicInt (&cfghistory.cancel, 1);
	SDL_WaitThread (cfghistory.thread, NULL);
	cfghistory.thread = NULL;
}

void CfgHistory_Start (const char *const *paths, int count)
{
	int i;

	if (!cfghistory.stale && count == cfghistory.count)
	{
		for (i = 0; i < count; i++)
			if (strcmp (paths[i], cfghistory.entries[i].path))
				break;
		if (i == count)
			return;
	}

	CfgHistory_Stop ();
	cfghistory.stopped = false;
	for (i = 0; i < cfghistory.count; i++)
		CfgHistory_FreeChanges (&cfghistory.entries[i].changes);
	free (cfghistory.entries);
	cfghistory.entries = NULL;
	cfghistory.count = 0;
	SDL_SetAtomicInt (&cfghistory.progress, 0);
	SDL_SetAtomicInt (&cfghistory.cancel, 0);
	if (count <= 0)
		return;

	cfghistory.entries = (cfghistoryentry_t *) calloc (count, sizeof (*cfghistory.entries));
	if (!cfghistory.entries)
		return;
	for (i = 0; i < count; i++)
	{
		q_strlcpy (cfghistory.entries[i].path, paths[i], sizeof (cfghistory.entries[i].path));
		cfghistory.entries[i].older = -1;
		SDL_SetAtomicInt (&cfghistory.entries[i].status, CFGHISTORY_PENDING);
	}
	cfghistory.count = count;

	cfghistory.thread = SDL_CreateThread (CfgHistory_Worker, "CfgHistory", NULL);
	if (!cfghistory.thread)
	{
		Con_DPrintf ("CfgHistory: couldn't create thread: %s\n", SDL_GetError ());
		for (i = 0; i < count; i++)
			SDL_SetAtomicInt (&cfghistory.entries[i].status, CFGHISTORY_UNREADABLE);
		SDL_SetAtomicInt (&cfghistory.progress, count);
		return; // still stale, so the next attempt starts over
	}
	cfghistory.stale = false;
}

cfghistorystatus_t CfgHistory_Get (int index, const cfgchange_t **changes, int *older)
{
	cfghistorystatus_t status;

	if (changes)
		*changes = NULL;
	if (older)
		*older = -1;
	if (index < 0 || index >= cfghistory.count)
		return CFGHISTORY_UNREADABLE;

	status = (cfghistorystatus_t) SDL_GetAtomicInt (&cfghistory.entries[index].status);
	if (status == CFGHISTORY_READY)
	{
		if (changes)
			*changes = cfghistory.entries[index].changes;
		if (older)
			*older = cfghistory.entries[index].older;
	}
	return status;
}

qboolean CfgHistory_Stopped (void)
{
	return cfghistory.stopped;
}

int CfgHistory_Progress (void)
{
	return SDL_GetAtomicInt (&cfghistory.progress);
}

/*
==============================================================================

	LIVE SETTINGS

==============================================================================
*/

typedef struct
{
	cfgsnapshot_t	*snap;
	cfgchange_t		**changes;
} cfglivecompare_t;

static cfgsetting_t *CfgHistory_Find (const cfgsnapshot_t *snap, cfgsettingtype_t type, const char *name)
{
	cfgsetting_t	key;
	int				lo = 0, hi = (int) VEC_SIZE (snap->settings) - 1;

	memset (&key, 0, sizeof (key));
	key.type = type;
	key.name = name;
	while (lo <= hi)
	{
		int mid = (lo + hi) / 2;
		int order = CfgHistory_CompareKeys (&key, &snap->settings[mid]);
		if (!order)
			return &snap->settings[mid];
		if (order < 0)
			hi = mid - 1;
		else
			lo = mid + 1;
	}
	return NULL;
}

// Splits "<bindmap> <key>" or "<key>". Returns the key number, or -1.
static int CfgHistory_ParseBindName (const char *name, int *bindmap)
{
	const char *space = strchr (name, ' ');

	*bindmap = 0;
	if (space && space != name)
	{
		char map[16];
		q_strlcpy (map, name, q_min (sizeof (map), (size_t) (space - name) + 1));
		*bindmap = Key_StringToBindmap (map);
		if (*bindmap < 0)
			return -1;
		name = space + 1;
	}
	return Key_StringToKeynum (name);
}

// The value config.cfg would save, not one a map or server has overridden.
static const char *CfgHistory_LiveCvar (const cvar_t *var)
{
	const char		*value;
	unsigned int	flags;

	return Cvar_MapLock_GetSavedState (var, &value, &flags) ? value : var->string;
}

static void CfgHistory_CompareLiveAlias (const char *name, const char *value, void *data)
{
	cfglivecompare_t	*ctx = (cfglivecompare_t *) data;
	cfgsetting_t		*s = CfgHistory_Find (ctx->snap, CFGSETTING_ALIAS, name);

	if (s)
	{
		s->live = true;
		if (strcmp (value, s->value))
			CfgHistory_AddChange (ctx->changes, CFGSETTING_ALIAS, name, value, s->value, false);
	}
	else if (ctx->snap->unaliasall)
		CfgHistory_AddChange (ctx->changes, CFGSETTING_ALIAS, name, value, NULL, false);
}

qboolean CfgHistory_CompareLive (const char *path, cfgchange_t **changes)
{
	cfgsnapshot_t		snap;
	cfglivecompare_t	ctx;
	int					i, map, key;

	if (!CfgHistory_LoadSnapshot (path, &snap))
		return false;

	ctx.snap = &snap;
	ctx.changes = changes;
	Alias_ForEachOwn (CfgHistory_CompareLiveAlias, &ctx);

	for (i = 0; i < (int) VEC_SIZE (snap.settings); i++)
	{
		const cfgsetting_t *s = &snap.settings[i];

		if (s->type == CFGSETTING_CVAR)
		{
			const cvar_t *var = Cvar_FindVar (s->name);
			if (var)
			{
				const char *live = CfgHistory_LiveCvar (var);
				if (!(var->flags & CVAR_ROM) && !CfgHistory_SameValue (s->type, live, s->value))
					CfgHistory_AddChange (changes, s->type, s->name, live, s->value, s->seta);
			}
			else if (s->seta)
				CfgHistory_AddChange (changes, s->type, s->name, NULL, s->value, true);
			// otherwise this engine doesn't have it, and exec would do nothing
		}
		else if (s->type == CFGSETTING_BIND)
		{
			const char *live;
			key = CfgHistory_ParseBindName (s->name, &map);
			if (key < 0)
				continue;
			live = Key_GetUserBinding (key, map);
			if (live && !*live)
				live = NULL;
			if (live ? strcmp (live, s->value) != 0 : *s->value != 0)
				CfgHistory_AddChange (changes, s->type, s->name, live, s->value, false);
		}
		else
		{
			if (!s->live && *s->value)
				CfgHistory_AddChange (changes, s->type, s->name, NULL, s->value, false);
		}
	}

	if (snap.unbindall)
	{
		for (map = 0; map < MAX_BINDMAPS; map++)
		{
			for (key = 0; key < MAX_KEYS; key++)
			{
				const char *live = Key_GetUserBinding (key, map);
				char name[64];
				if (!live || !*live)
					continue;
				if (map)
					q_snprintf (name, sizeof (name), "%i %s", map, Key_KeynumToString (key));
				else
					q_strlcpy (name, Key_KeynumToString (key), sizeof (name));
				if (!CfgHistory_Find (&snap, CFGSETTING_BIND, name))
					CfgHistory_AddChange (changes, CFGSETTING_BIND, name, live, NULL, false);
			}
		}
	}

	CfgHistory_FinishChanges (*changes);
	CfgHistory_FreeSnapshot (&snap);
	return true;
}

static qboolean CfgHistory_MentionsSecret (const char *str)
{
	return str && (q_strcasestr (str, "secret") || q_strcasestr (str, "token") ||
		q_strcasestr (str, "apikey") || q_strcasestr (str, "api_key") || q_strcasestr (str, "webhook") ||
		CFG_MentionsCredential (str));
}

// anyone with a webhook's address can post to it
static qboolean CfgHistory_IsWebhook (const char *str)
{
	return str && q_strcasestr (str, "/webhooks/");
}

qboolean CfgHistory_IsSecret (const cfgchange_t *change)
{
	if (change->type == CFGSETTING_CVAR)
		return CFG_IsCredential (change->name) || CfgHistory_MentionsSecret (change->name) ||
			CfgHistory_IsWebhook (change->oldvalue) || CfgHistory_IsWebhook (change->newvalue);
	// a bind or alias can set a password
	return CfgHistory_MentionsSecret (change->name) ||
		CfgHistory_MentionsSecret (change->oldvalue) || CfgHistory_MentionsSecret (change->newvalue);
}

const char *CfgHistory_Blocked (const cfgchange_t *change, const char *value)
{
	const cvar_t	*var;
	int				map;

	if (change->type == CFGSETTING_BIND)
		return CfgHistory_ParseBindName (change->name, &map) < 0 ? "Not a key in this version" : NULL;
	if (change->type == CFGSETTING_ALIAS)
		return NULL;
	var = Cvar_FindVar (change->name);
	if (!value)
		return "Didn't exist before";
	if (!var)
		return change->seta ? NULL : "Not in this version";
	if (var->flags & CVAR_LOCKED)
		return "Locked by the current map";
	return (var->flags & CVAR_ROM) ? "Read-only" : NULL;
}

// Whether a changed video setting waits for vid_restart, which config.cfg also ends with.
static qboolean CfgHistory_NeedsVidRestart (const char *name)
{
	return !strncmp (name, "vid_", 4) && strcmp (name, "vid_saveresize") &&
		strcmp (name, "vid_vsync") && strcmp (name, "vid_fxaa");
}

qboolean CfgHistory_Apply (const cfgchange_t *change, const char *value)
{
	if (CfgHistory_Blocked (change, value))
		return false;

	// The values came from config lines, so they can't contain quotes or newlines.
	switch (change->type)
	{
	case CFGSETTING_BIND:
	{
		int map, key = CfgHistory_ParseBindName (change->name, &map);
		Key_SetBinding (key, value && *value ? value : NULL, map);
		break;
	}
	case CFGSETTING_ALIAS:
		Cbuf_AddText (value ? "alias \"" : "unalias \"");
		Cbuf_AddText (change->name);
		if (value)
		{
			Cbuf_AddText ("\" \"");
			Cbuf_AddText (value);
		}
		Cbuf_AddText ("\"\n");
		break;
	case CFGSETTING_CVAR:
		// a bare name would run an alias that has the same one
		Cbuf_AddText (change->seta ? "seta \"" : "set \"");
		Cbuf_AddText (change->name);
		Cbuf_AddText ("\" \"");
		Cbuf_AddText (value);
		Cbuf_AddText ("\"\n");
		if (CfgHistory_NeedsVidRestart (change->name))
			Cbuf_AddText ("vid_restart\n");
		break;
	}
	return true;
}
