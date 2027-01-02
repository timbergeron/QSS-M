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
// cvarhistory.c -- bundled cvar/command first-seen history (cvarlist -l, cmdlist -l, whatsnew, describe) // woods #cvarhistory

#include "quakedef.h"
#include "json.h"
#include "cvarhistory.h"
#include "descriptions.h"

#define CVARHIST_PATH			"misc/history.json"
#define CVARHIST_SCHEMA			1
#define CVARHIST_MAX_BYTES		(4 * 1024 * 1024)
#define CVARHIST_MAX_ENTRIES	20000
#define CVARHIST_MAX_RELEASES	512

extern int con_linewidth;

typedef struct
{
	const char	*version;
	const char	*date;
} cvarhist_release_t;

typedef enum
{
	CVARHIST_DEFAULT_NONE = 0,
	CVARHIST_DEFAULT_VERSION = 1,
	CVARHIST_DEFAULT_DATE = 2
} cvarhist_defaultmode_t;

static json_t				*hist_json;
static cvarhist_t			*hist_entries;
static int					hist_count;
static cvarhist_release_t	*hist_releases;
static int					hist_release_count;
static qboolean				hist_attempted;
static char					hist_prev_version[64];
static char					hist_prev_seen_date[16];
static cvarhist_defaultmode_t	hist_default_mode;

static qboolean CvarHist_IsDigits (const char *s, size_t len)
{
	size_t i;

	if (!s || !len)
		return false;
	for (i = 0; i < len; i++)
		if (s[i] < '0' || s[i] > '9')
			return false;
	return true;
}

static qboolean CvarHist_DateIsValid (const char *s)
{
	if (!s || strlen (s) != 10)
		return false;
	return CvarHist_IsDigits (s, 4) && s[4] == '-' &&
		CvarHist_IsDigits (s + 5, 2) && s[7] == '-' &&
		CvarHist_IsDigits (s + 8, 2);
}

static qboolean CvarHist_ParseVersion (const char *s, int *major, int *minor, int *patch, const char **suffix_out)
{
	const char *p = s;
	int parts[3] = { 0, 0, 0 };
	int count = 0;

	if (!p || !*p)
		return false;
	if (*p == 'v' || *p == 'V')
		p++;
	if (*p < '0' || *p > '9')
		return false;

	while (count < 3)
	{
		int val = 0;
		int digits = 0;

		while (*p >= '0' && *p <= '9')
		{
			if (val > 100000)
				return false;
			val = val * 10 + (*p - '0');
			p++;
			digits++;
		}
		if (!digits)
			return false;
		parts[count++] = val;
		if (*p == '.')
		{
			p++;
			continue;
		}
		break;
	}

	if (count < 2)
		return false;
	if (*p && *p != '-')
		return false;

	if (major) *major = parts[0];
	if (minor) *minor = parts[1];
	if (patch) *patch = parts[2];
	if (suffix_out) *suffix_out = (*p == '-') ? (p + 1) : "";
	return true;
}

static int CvarHist_CompareSemver (int lmaj, int lmin, int lpat, int rmaj, int rmin, int rpat)
{
	if (lmaj != rmaj) return (lmaj < rmaj) ? -1 : 1;
	if (lmin != rmin) return (lmin < rmin) ? -1 : 1;
	if (lpat != rpat) return (lpat < rpat) ? -1 : 1;
	return 0;
}

static qboolean CvarHist_Parse (const char *text)
{
	json_t *json = JSON_Parse (text);
	const jsonentry_t *array, *rel_array, *entry;
	const double *schema;
	cvarhist_t *rows = NULL;
	cvarhist_release_t *rels = NULL;
	int count = 0, rel_count = 0, i = 0;

	if (!json || !json->root || json->root->type != JSON_OBJECT)
		goto fail;
	schema = JSON_FindNumber (json->root, "schema");
	rel_array = JSON_Find (json->root, "releases", JSON_ARRAY);
	array = JSON_Find (json->root, "entries", JSON_ARRAY);
	if (!schema || *schema != CVARHIST_SCHEMA || !rel_array || !array)
		goto fail;

	for (entry = rel_array->firstchild; entry; entry = entry->next)
		if (++rel_count > CVARHIST_MAX_RELEASES)
			goto fail;
	if (rel_count)
	{
		rels = (cvarhist_release_t *)calloc (rel_count, sizeof (*rels));
		if (!rels)
			goto fail;
		i = 0;
		for (entry = rel_array->firstchild; entry; entry = entry->next, ++i)
		{
			if (entry->type != JSON_OBJECT)
				goto fail;
			rels[i].version = JSON_FindString (entry, "version");
			rels[i].date = JSON_FindString (entry, "date");
			if (!rels[i].version || !CvarHist_ParseVersion (rels[i].version, NULL, NULL, NULL, NULL) ||
				!CvarHist_DateIsValid (rels[i].date))
				goto fail;
		}
	}

	for (entry = array->firstchild; entry; entry = entry->next)
		if (++count > CVARHIST_MAX_ENTRIES)
			goto fail;
	if (!count || !(rows = (cvarhist_t *)calloc (count, sizeof (*rows))))
		goto fail;

	i = 0;
	for (entry = array->firstchild; entry; entry = entry->next, ++i)
	{
		const char *kind;

		if (entry->type != JSON_OBJECT)
			goto fail;
		rows[i].name = JSON_FindString (entry, "name");
		kind = JSON_FindString (entry, "kind");
		rows[i].date = JSON_FindString (entry, "date");
		rows[i].engine = JSON_FindString (entry, "engine");
		rows[i].version = JSON_FindString (entry, "version");

		if (!rows[i].name || !*rows[i].name || strlen (rows[i].name) >= MAXCMDLINE ||
			!kind || !rows[i].engine || !*rows[i].engine)
			goto fail;
		if (!strcmp (kind, "cvar"))
			rows[i].kind = CVARHIST_CVAR;
		else if (!strcmp (kind, "cmd"))
			rows[i].kind = CVARHIST_CMD;
		else
			goto fail;
		if (rows[i].date && !CvarHist_DateIsValid (rows[i].date))
			goto fail;
		if (rows[i].version && strcmp (rows[i].version, "unreleased") &&
			!CvarHist_ParseVersion (rows[i].version, NULL, NULL, NULL, NULL))
			goto fail;
		if (i)
		{
			int cmp = q_strcasecmp (rows[i - 1].name, rows[i].name);
			if (cmp > 0 || (cmp == 0 && rows[i - 1].kind == rows[i].kind))
				goto fail;
		}
	}

	hist_json = json;
	hist_entries = rows;
	hist_count = count;
	hist_releases = rels;
	hist_release_count = rel_count;
	return true;

fail:
	free (rels);
	free (rows);
	JSON_Free (json);
	return false;
}

static void CvarHist_LoadOnce (void)
{
	fshandle_t file;
	int length;
	char *text;
	qboolean valid = false;

	if (hist_attempted)
		return;
	hist_attempted = true;
	length = COM_FOpenFile (CVARHIST_PATH, &file, NULL);
	if (length < 0)
	{
		Con_DPrintf ("cvarhistory: %s not found\n", CVARHIST_PATH);
		return;
	}
	if (length > 0 && length <= CVARHIST_MAX_BYTES && (text = (char *)malloc ((size_t)length + 1)) != NULL)
	{
		if (FS_fread (text, 1, length, &file) == (size_t)length && !memchr (text, 0, length))
		{
			text[length] = 0;
			valid = CvarHist_Parse (text);
		}
		free (text);
	}
	FS_fclose (&file);
	if (!valid)
		Con_Warning ("cvarhistory: ignoring invalid %s\n", CVARHIST_PATH);
}

qboolean CvarHist_Available (void)
{
	CvarHist_LoadOnce ();
	return hist_count > 0;
}

const cvarhist_t *CvarHist_Find (const char *name, cvarhistkind_t kind)
{
	int low = 0, high, mid, i;

	if (!name || !*name)
		return NULL;
	CvarHist_LoadOnce ();
	high = hist_count;
	while (low < high)
	{
		int cmp;
		mid = low + (high - low) / 2;
		cmp = q_strcasecmp (hist_entries[mid].name, name);
		if (cmp < 0)
			low = mid + 1;
		else
			high = mid;
	}
	if (low >= hist_count || q_strcasecmp (hist_entries[low].name, name) != 0)
		return NULL;

	if (kind == CVARHIST_ANY)
		return &hist_entries[low];

	for (i = low; i < hist_count && q_strcasecmp (hist_entries[i].name, name) == 0; i++)
	{
		if (hist_entries[i].kind == kind)
			return &hist_entries[i];
	}
	return NULL;
}

int CvarHist_CompareDateDesc (const cvarhist_t *a, const char *name_a,
	const cvarhist_t *b, const char *name_b)
{
	const char *da = (a && a->date) ? a->date : NULL;
	const char *db = (b && b->date) ? b->date : NULL;
	int ra = da ? 2 : (a ? 1 : 0);
	int rb = db ? 2 : (b ? 1 : 0);

	if (ra != rb)
		return (ra > rb) ? -1 : 1;
	if (da && db)
	{
		int cmp = strcmp (db, da); /* newest first */
		if (cmp != 0)
			return cmp;
	}
	return q_strcasecmp (name_a ? name_a : "", name_b ? name_b : "");
}

static int CvarHist_CompareDateAsc (const cvarhist_t *a, const char *name_a,
	const cvarhist_t *b, const char *name_b)
{
	const char *da = (a && a->date) ? a->date : NULL;
	const char *db = (b && b->date) ? b->date : NULL;
	int ra = da ? 2 : (a ? 1 : 0);
	int rb = db ? 2 : (b ? 1 : 0);

	if (ra != rb)
		return (ra < rb) ? -1 : 1;
	if (da && db)
	{
		int cmp = strcmp (da, db); /* oldest first so newest sits at the bottom */
		if (cmp != 0)
			return cmp;
	}
	return q_strcasecmp (name_a ? name_a : "", name_b ? name_b : "");
}

qboolean CvarHist_IsVersionToken (const char *arg)
{
	return CvarHist_ParseVersion (arg, NULL, NULL, NULL, NULL);
}

qboolean CvarHist_IsYearToken (const char *arg)
{
	size_t len;
	int year;

	if (!arg)
		return false;
	len = strlen (arg);
	if (len == 4)
	{
		if (!CvarHist_IsDigits (arg, 4))
			return false;
	}
	else if (len == 7)
	{
		if (!CvarHist_IsDigits (arg, 4) || arg[4] != '-' || !CvarHist_IsDigits (arg + 5, 2))
			return false;
	}
	else if (len == 10)
	{
		if (!CvarHist_DateIsValid (arg))
			return false;
	}
	else
	{
		return false;
	}

	year = atoi (arg);
	return year >= 1990 && year <= 2099;
}

static const char *CvarHist_CanonicalEngineFilter (const char *filter)
{
	if (!filter || !*filter)
		return NULL;
	if (!q_strcasecmp (filter, "qssm") || !q_strcasecmp (filter, "qss-m"))
		return "QSS-M";
	if (!q_strcasecmp (filter, "qss"))
		return "QSS";
	if (!q_strcasecmp (filter, "qs") || !q_strcasecmp (filter, "quakespasm"))
		return "QuakeSpasm";
	if (!q_strcasecmp (filter, "fitz") || !q_strcasecmp (filter, "fitzquake") ||
		!q_strcasecmp (filter, "quake") || !q_strcasecmp (filter, "quake/fitzquake") ||
		!q_strcasecmp (filter, "quake/fitz") || !q_strcasecmp (filter, "id"))
		return "Quake/FitzQuake";
	return NULL;
}

qboolean CvarHist_IsValidEngineFilter (const char *filter)
{
	return CvarHist_CanonicalEngineFilter (filter) != NULL;
}

qboolean CvarHist_MatchEngine (const char *entry_engine, const char *filter)
{
	const char *canon = CvarHist_CanonicalEngineFilter (filter);
	if (!canon || !entry_engine)
		return false;
	return !q_strcasecmp (entry_engine, canon);
}

qboolean CvarHist_MatchDate (const cvarhist_t *entry, const char *date_filter)
{
	size_t len;

	if (!entry || !entry->date || !date_filter || !*date_filter)
		return false;
	len = strlen (date_filter);
	return !strncmp (entry->date, date_filter, len);
}

qboolean CvarHist_AddedSinceVersion (const cvarhist_t *entry, const char *since_ver)
{
	int smaj, smin, spat;
	int emaj, emin, epat;

	if (!entry || !entry->version || !since_ver)
		return false;
	if (!CvarHist_ParseVersion (since_ver, &smaj, &smin, &spat, NULL))
		return false;
	if (!strcmp (entry->version, "unreleased"))
	{
		/* Unreleased items follow the current / latest tagged release,
		   not arbitrary future versions such as 9.9. */
		int cmaj = QSSM_VER_MAJOR, cmin = QSSM_VER_MINOR, cpat = QSSM_VER_PATCH;
		if (hist_release_count > 0)
		{
			int rmaj, rmin, rpat;
			if (CvarHist_ParseVersion (hist_releases[hist_release_count - 1].version, &rmaj, &rmin, &rpat, NULL) &&
				CvarHist_CompareSemver (rmaj, rmin, rpat, cmaj, cmin, cpat) > 0)
			{
				cmaj = rmaj;
				cmin = rmin;
				cpat = rpat;
			}
		}
		return CvarHist_CompareSemver (smaj, smin, spat, cmaj, cmin, cpat) <= 0;
	}
	if (!CvarHist_ParseVersion (entry->version, &emaj, &emin, &epat, NULL))
		return false;
	return CvarHist_CompareSemver (emaj, emin, epat, smaj, smin, spat) > 0;
}

static qboolean CvarHist_AddedAfterDate (const cvarhist_t *entry, const char *after_date)
{
	if (!entry || !entry->date || !after_date || !CvarHist_DateIsValid (after_date))
		return false;
	return strcmp (entry->date, after_date) > 0;
}

const char *CvarHist_DateDisplay (const cvarhist_t *entry)
{
	if (!entry)
		return "unknown";
	return entry->date ? entry->date : "2010 or earlier";
}

const char *CvarHist_EngineShort (const char *engine)
{
	if (!engine || !*engine)
		return "(runtime)";
	if (!q_strcasecmp (engine, "QuakeSpasm"))
		return "QS";
	if (!q_strcasecmp (engine, "Quake/FitzQuake"))
		return "Quake/Fitz";
	return engine;
}

void CvarHist_FormatDescribeLine (const cvarhist_t *entry, char *buf, size_t bufsize)
{
	const char *date_str;

	if (!buf || !bufsize)
		return;
	buf[0] = 0;
	if (!entry)
		return;

	date_str = CvarHist_DateDisplay (entry);
	if (entry->version && *entry->version)
		q_snprintf (buf, bufsize, "Added: %s (%s, %s)", date_str, entry->engine, entry->version);
	else
		q_snprintf (buf, bufsize, "Added: %s (%s)", date_str, entry->engine);
}

/*
============
CvarHist_EntryIsActive

Only report cvars and commands that actually exist in this build.
============
*/
static qboolean CvarHist_EntryIsActive (const cvarhist_t *e)
{
	if (!e)
		return false;
	if (e->kind == CVARHIST_CVAR)
		return Cvar_FindVar (e->name) != NULL;
	if (e->kind == CVARHIST_CMD)
		return Cmd_Exists (e->name) && !Cmd_IsReservedName (e->name);
	return false;
}

const char *CvarHist_LatestDate (void)
{
	int i;
	const char *best = NULL;

	CvarHist_LoadOnce ();
	for (i = 0; i < hist_count; i++)
	{
		const cvarhist_t *e = &hist_entries[i];
		if (!e->date || !CvarHist_EntryIsActive (e))
			continue;
		if (!best || strcmp (e->date, best) > 0)
			best = e->date;
	}
	return best;
}

static void CvarHist_CountSinceVersion (const char *since_ver, int *out_cvars, int *out_cmds)
{
	int i, cvars = 0, cmds = 0;

	CvarHist_LoadOnce ();
	for (i = 0; i < hist_count; i++)
	{
		const cvarhist_t *e = &hist_entries[i];
		if (!CvarHist_AddedSinceVersion (e, since_ver))
			continue;
		if (!CvarHist_EntryIsActive (e))
			continue;
		if (e->kind == CVARHIST_CVAR)
			cvars++;
		else if (e->kind == CVARHIST_CMD)
			cmds++;
	}
	if (out_cvars) *out_cvars = cvars;
	if (out_cmds) *out_cmds = cmds;
}

static void CvarHist_CountAfterDate (const char *after_date, int *out_cvars, int *out_cmds)
{
	int i, cvars = 0, cmds = 0;

	CvarHist_LoadOnce ();
	for (i = 0; i < hist_count; i++)
	{
		const cvarhist_t *e = &hist_entries[i];
		if (!CvarHist_AddedAfterDate (e, after_date))
			continue;
		if (!CvarHist_EntryIsActive (e))
			continue;
		if (e->kind == CVARHIST_CVAR)
			cvars++;
		else if (e->kind == CVARHIST_CMD)
			cmds++;
	}
	if (out_cvars) *out_cvars = cvars;
	if (out_cmds) *out_cmds = cmds;
}

/*
============
CvarHist_ReadConfigHeader

Reads "// QSS-M <version>" and "// history-seen <YYYY-MM-DD>" from the active
config file (configs/config.cfg via COM_ConfigFileEffectivePath, falling back
to config.cfg only if configs/config.cfg does not exist).
============
*/
static qboolean CvarHist_ReadConfigHeader (char *ver_out, size_t ver_size, char *seen_out, size_t seen_size)
{
	static const char ver_prefix[] = "// QSS-M ";
	static const char seen_prefix[] = "// history-seen ";
	char cfg_rel[MAX_QPATH];
	char path[MAX_OSPATH];
	char line[256];
	FILE *f;
	int lines = 0;

	ver_out[0] = 0;
	seen_out[0] = 0;
	if (!com_gamedir[0])
		return false;

	COM_ConfigFileEffectivePath ("config.cfg", cfg_rel, sizeof (cfg_rel));
	q_snprintf (path, sizeof (path), "%s/%s", com_gamedir, cfg_rel);
	f = fopen (path, "rb");
	if (!f && q_strcasecmp (cfg_rel, "config.cfg") != 0)
	{
		q_snprintf (path, sizeof (path), "%s/config.cfg", com_gamedir);
		f = fopen (path, "rb");
	}
	if (!f)
		return false;

	while (lines++ < 48 && fgets (line, sizeof (line), f))
	{
		size_t len = strlen (line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
			line[--len] = 0;
		if (!ver_out[0] && !strncmp (line, ver_prefix, sizeof (ver_prefix) - 1))
		{
			const char *ver = line + sizeof (ver_prefix) - 1;
			if (CvarHist_ParseVersion (ver, NULL, NULL, NULL, NULL))
				q_strlcpy (ver_out, ver, ver_size);
		}
		else if (!seen_out[0] && !strncmp (line, seen_prefix, sizeof (seen_prefix) - 1))
		{
			const char *date = line + sizeof (seen_prefix) - 1;
			if (CvarHist_DateIsValid (date))
				q_strlcpy (seen_out, date, seen_size);
		}
	}

	fclose (f);
	return ver_out[0] != 0 || seen_out[0] != 0;
}

void CvarHist_CheckUpdateOnStartup (void)
{
	int pmaj, pmin, ppat;
	const char *psuf = "";
	int cmp;
	int new_cvars = 0, new_cmds = 0;
	qboolean version_upgraded = false;
	const char *latest_date;

	if (isDedicated)
		return;

	hist_default_mode = CVARHIST_DEFAULT_NONE;
	if (!CvarHist_ReadConfigHeader (hist_prev_version, sizeof (hist_prev_version),
		hist_prev_seen_date, sizeof (hist_prev_seen_date)))
		return;

	if (hist_prev_version[0])
	{
		if (!CvarHist_ParseVersion (hist_prev_version, &pmaj, &pmin, &ppat, &psuf))
		{
			hist_prev_version[0] = 0;
		}
		else
		{
			cmp = CvarHist_CompareSemver (QSSM_VER_MAJOR, QSSM_VER_MINOR, QSSM_VER_PATCH, pmaj, pmin, ppat);
			if (cmp > 0)
			{
				version_upgraded = true;
			}
			else if (cmp == 0 && strcmp (hist_prev_version, QSSM_VER_STRING) != 0)
			{
				/* e.g. upgraded from tagged 1.7.0 to a post-1.7.0 dev build with suffix */
				const char *cur_suffix = "" QSSM_VER_SUFFIX;
				if (!psuf[0] && cur_suffix[0])
					version_upgraded = true;
			}
		}
	}

	if (version_upgraded)
	{
		CvarHist_CountSinceVersion (hist_prev_version, &new_cvars, &new_cmds);
		if (new_cvars + new_cmds > 0)
		{
			hist_default_mode = CVARHIST_DEFAULT_VERSION;
			Con_SafePrintf ("Updated from QSS-M %s: %i new %s and %i new %s -- run \"whatsnew\" to see them.\n",
				hist_prev_version,
				new_cvars, (new_cvars == 1) ? "cvar" : "cvars",
				new_cmds, (new_cmds == 1) ? "command" : "commands");
			return;
		}
	}

	/* Dev-to-dev update (same semver, e.g. 1.7.0-old -> 1.7.0-new): compare
	   against the newest entry date recorded on the previous run. */
	latest_date = CvarHist_LatestDate ();
	if (hist_prev_seen_date[0] && latest_date && strcmp (latest_date, hist_prev_seen_date) > 0)
	{
		CvarHist_CountAfterDate (hist_prev_seen_date, &new_cvars, &new_cmds);
		if (new_cvars + new_cmds > 0)
		{
			hist_default_mode = CVARHIST_DEFAULT_DATE;
			Con_SafePrintf ("Updated since %s: %i new %s and %i new %s -- run \"whatsnew\" to see them.\n",
				hist_prev_seen_date,
				new_cvars, (new_cvars == 1) ? "cvar" : "cvars",
				new_cmds, (new_cmds == 1) ? "command" : "commands");
		}
	}
}

static int CvarHist_PtrCompareAsc (const void *pa, const void *pb)
{
	const cvarhist_t *a = *(const cvarhist_t *const *)pa;
	const cvarhist_t *b = *(const cvarhist_t *const *)pb;
	return CvarHist_CompareDateAsc (a, a->name, b, b->name);
}

/*
============
CvarHist_DefaultSinceVersion

Picks the best default version for bare `whatsnew` when no dev-date update is active:
1. The last version the player ran (if newer entries exist since it).
2. Otherwise the newest release in history.json that has newer entries after it
   (e.g. "1.7.0" on post-1.7.0 builds).
3. Otherwise the second-newest release (so an exact release shows what's new in it).
============
*/
static const char *CvarHist_DefaultSinceVersion (void)
{
	int i, cvars, cmds;

	if (hist_default_mode == CVARHIST_DEFAULT_VERSION && hist_prev_version[0])
	{
		CvarHist_CountSinceVersion (hist_prev_version, &cvars, &cmds);
		if (cvars + cmds > 0)
			return hist_prev_version;
	}

	CvarHist_LoadOnce ();
	for (i = hist_release_count - 1; i >= 0; i--)
	{
		CvarHist_CountSinceVersion (hist_releases[i].version, &cvars, &cmds);
		if (cvars + cmds > 0)
			return hist_releases[i].version;
	}
	if (hist_release_count >= 2)
		return hist_releases[hist_release_count - 2].version;
	if (hist_release_count == 1)
		return hist_releases[0].version;
	return NULL;
}

/*
============
CvarHist_TruncateOneLine

Copies desc into out, truncating to at most maxcols characters (with "..."
at a word boundary where possible) so whatsnew rows stay on one console line.
============
*/
static void CvarHist_TruncateOneLine (const char *desc, char *out, size_t outsize, int maxcols)
{
	size_t len, cut, space;

	if (!out || !outsize)
		return;
	out[0] = 0;
	if (!desc || !*desc || maxcols <= 0)
		return;

	if ((size_t)maxcols >= outsize)
		maxcols = (int)outsize - 1;

	len = strlen (desc);
	if ((int)len <= maxcols)
	{
		memcpy (out, desc, len + 1);
		return;
	}
	if (maxcols <= 3)
	{
		memset (out, '.', (size_t)maxcols);
		out[maxcols] = 0;
		return;
	}

	cut = (size_t)(maxcols - 3);
	space = cut;
	while (space > 0 && desc[space] != ' ')
		space--;
	if (space >= cut / 2)
		cut = space;
	while (cut > 0 && (desc[cut - 1] == ' ' || desc[cut - 1] == ',' || desc[cut - 1] == ';'))
		cut--;

	memcpy (out, desc, cut);
	memcpy (out + cut, "...", 4);
}

static void CvarHist_PrintWhatsNewSection (const char *title, const cvarhist_t **items, int count)
{
	int i, width, name_col;
	char line[256];

	if (!count)
		return;
	width = (con_linewidth >= 40) ? con_linewidth : 78;
	if (width > (int)sizeof (line) - 1)
		width = (int)sizeof (line) - 1;
	name_col = (width >= 96) ? 26 : 22;

	Con_SafePrintf ("\n^m%s (%i):^m\n", title, count);
	for (i = 0; i < count; i++)
	{
		const cvarhist_t *e = items[i];
		const char *desc = Desc_Short (e->name);
		const char *date_str = CvarHist_DateDisplay (e);
		int prefix_len, avail;

		/* "  YYYY-MM-DD  <name>" */
		prefix_len = 2 + (int)strlen (date_str) + 2 + q_max ((int)strlen (e->name), name_col) + 1;
		avail = (width - 1) - prefix_len;

		if (desc && *desc && avail >= 12)
		{
			char shortbuf[256];
			CvarHist_TruncateOneLine (desc, shortbuf, sizeof (shortbuf), avail);
			Con_SafePrintf ("  %-10s  %-*s %s\n", date_str, name_col, e->name, shortbuf);
		}
		else
		{
			Con_SafePrintf ("  %-10s  %s\n", date_str, e->name);
		}
	}
}

/*
============
CvarHist_WhatsNew_f

whatsnew [version|YYYY-MM-DD] : list cvars and commands added since a release or date
============
*/
static void CvarHist_WhatsNew_f (void)
{
	const char *since_ver = NULL;
	const char *after_date = NULL;
	const cvarhist_t **cvars = NULL;
	const cvarhist_t **cmds = NULL;
	int ncvars = 0, ncmds = 0, i;

	CvarHist_LoadOnce ();
	if (!hist_count)
	{
		Con_SafePrintf ("whatsnew: history is unavailable (%s missing from qssm.pak)\n", CVARHIST_PATH);
		return;
	}

	if (Cmd_Argc () >= 2)
	{
		const char *arg = Cmd_Argv (1);
		if (!strcmp (arg, "-h") || !strcmp (arg, "--help"))
		{
			Con_SafePrintf ("whatsnew [version|YYYY-MM-DD] : list cvars and commands added since a release or date\n");
			if (hist_release_count > 0)
			{
				Con_SafePrintf ("  releases:");
				for (i = 0; i < hist_release_count; i++)
					Con_SafePrintf (" %s", hist_releases[i].version);
				Con_SafePrintf ("\n");
			}
			return;
		}
		if (CvarHist_IsVersionToken (arg))
		{
			since_ver = (arg[0] == 'v' || arg[0] == 'V') ? (arg + 1) : arg;
		}
		else if (CvarHist_DateIsValid (arg))
		{
			after_date = arg;
		}
		else
		{
			Con_SafePrintf ("whatsnew: \"%s\" is not a version or YYYY-MM-DD date (try e.g. whatsnew 1.7.0)\n", arg);
			return;
		}
	}
	else if (hist_default_mode == CVARHIST_DEFAULT_DATE && hist_prev_seen_date[0])
	{
		after_date = hist_prev_seen_date;
	}
	else
	{
		since_ver = CvarHist_DefaultSinceVersion ();
		if (!since_ver)
		{
			Con_SafePrintf ("whatsnew: no releases found in %s\n", CVARHIST_PATH);
			return;
		}
	}

	cvars = (const cvarhist_t **)malloc ((size_t)hist_count * sizeof (*cvars));
	cmds = (const cvarhist_t **)malloc ((size_t)hist_count * sizeof (*cmds));
	if (!cvars || !cmds)
	{
		free (cvars);
		free (cmds);
		Con_SafePrintf ("whatsnew: out of memory\n");
		return;
	}

	for (i = 0; i < hist_count; i++)
	{
		const cvarhist_t *e = &hist_entries[i];
		if (after_date ? !CvarHist_AddedAfterDate (e, after_date) : !CvarHist_AddedSinceVersion (e, since_ver))
			continue;
		if (!CvarHist_EntryIsActive (e))
			continue;
		if (e->kind == CVARHIST_CVAR)
			cvars[ncvars++] = e;
		else if (e->kind == CVARHIST_CMD)
			cmds[ncmds++] = e;
	}

	if (!ncvars && !ncmds)
	{
		if (after_date)
			Con_SafePrintf ("No new cvars or commands since %s.\n", after_date);
		else
			Con_SafePrintf ("No new cvars or commands since QSS-M %s.\n", since_ver);
		free (cvars);
		free (cmds);
		return;
	}

	/* Print oldest to newest so the latest additions stay visible above the prompt. */
	qsort (cvars, (size_t)ncvars, sizeof (*cvars), CvarHist_PtrCompareAsc);
	qsort (cmds, (size_t)ncmds, sizeof (*cmds), CvarHist_PtrCompareAsc);

	if (after_date)
		Con_SafePrintf ("\nNew since ^m%s^m:\n", after_date);
	else
		Con_SafePrintf ("\nNew since QSS-M ^m%s^m:\n", since_ver);
	CvarHist_PrintWhatsNewSection ("Commands", cmds, ncmds);
	CvarHist_PrintWhatsNewSection ("Cvars", cvars, ncvars);
	Con_SafePrintf ("\n^m%i^m new %s, ^m%i^m new %s since ^m%s^m  (use \"describe <name>\" for details)\n",
		ncvars, (ncvars == 1) ? "cvar" : "cvars",
		ncmds, (ncmds == 1) ? "command" : "commands",
		after_date ? after_date : since_ver);

	free (cvars);
	free (cmds);
}

static void CvarHist_WhatsNew_Completion_f (const char *partial)
{
	int i;

	if (Cmd_Argc () != 2)
		return;
	CvarHist_LoadOnce ();
	for (i = hist_release_count - 1; i >= 0; i--)
		Con_AddToTabList (hist_releases[i].version, partial, NULL, NULL);
}

void CvarHist_Init (void)
{
	cmd_function_t *cmd = Cmd_AddCommand ("whatsnew", CvarHist_WhatsNew_f);
	if (cmd)
		cmd->completion = CvarHist_WhatsNew_Completion_f;
}
