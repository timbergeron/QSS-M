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
// descriptions.c -- bundled cvar/command descriptions (menu tooltips, "describe")

#include "quakedef.h"
#include "json.h"
#include "descriptions.h"

#define DESC_PATH		"misc/descriptions.json"
#define DESC_SCHEMA		1
#define DESC_MAX_BYTES	(4 * 1024 * 1024)
#define DESC_MAX_ENTRIES	20000
#define DESC_SHORT_MAX	160
#define DESC_LONG_MAX	4096

typedef struct
{
	const char	*name;
	const char	*shortdesc;
	const char	*longdesc;	// never NULL once loaded; falls back to shortdesc
} desc_t;

static json_t		*desc_json;
static desc_t	*descs;
static int			desc_count;
static qboolean		desc_attempted;

static qboolean Desc_TextIsValid (const char *text, size_t maxlen, qboolean multiline)
{
	const unsigned char *ch;

	if (!text || !*text || strlen (text) > maxlen)
		return false;
	for (ch = (const unsigned char *)text; *ch; ++ch)
		if ((*ch < 32 || *ch > 126) && !(multiline && *ch == '\n'))
			return false;
	return true;
}

/* Anything unexpected rejects the whole file: the exporter and CI guarantee
   the shape, so a mismatch means a damaged or foreign file. */
static qboolean Desc_Parse (const char *text)
{
	json_t *json = JSON_Parse (text);
	const jsonentry_t *array, *entry;
	const double *schema;
	desc_t *rows = NULL;
	int count = 0, i = 0;

	if (!json || !json->root || json->root->type != JSON_OBJECT)
		goto fail;
	schema = JSON_FindNumber (json->root, "schema");
	array = JSON_Find (json->root, "entries", JSON_ARRAY);
	if (!schema || *schema != DESC_SCHEMA || !array)
		goto fail;
	for (entry = array->firstchild; entry; entry = entry->next)
		if (++count > DESC_MAX_ENTRIES)
			goto fail;
	if (!count || !(rows = (desc_t *)calloc (count, sizeof (*rows))))
		goto fail;
	for (entry = array->firstchild; entry; entry = entry->next, ++i)
	{
		if (entry->type != JSON_OBJECT)
			goto fail;
		rows[i].name = JSON_FindString (entry, "name");
		rows[i].shortdesc = JSON_FindString (entry, "short");
		rows[i].longdesc = JSON_FindString (entry, "long");
		if (!rows[i].name || !*rows[i].name || strlen (rows[i].name) >= MAXCMDLINE ||
			(i && q_strcasecmp (rows[i - 1].name, rows[i].name) >= 0) ||
			!Desc_TextIsValid (rows[i].shortdesc, DESC_SHORT_MAX, false) ||
			(rows[i].longdesc && !Desc_TextIsValid (rows[i].longdesc, DESC_LONG_MAX, true)))
			goto fail;
		if (!rows[i].longdesc)
			rows[i].longdesc = rows[i].shortdesc;
	}
	desc_json = json;
	descs = rows;
	desc_count = count;
	return true;
fail:
	free (rows);
	JSON_Free (json);
	return false;
}

static void Desc_LoadOnce (void)
{
	fshandle_t file;
	int length;
	char *text;
	qboolean valid = false;

	if (desc_attempted)
		return;
	desc_attempted = true;
	length = COM_FOpenFile (DESC_PATH, &file, NULL);
	if (length < 0)
	{
		Con_DPrintf ("descriptions: %s not found\n", DESC_PATH);
		return;
	}
	if (length > 0 && length <= DESC_MAX_BYTES && (text = (char *)malloc ((size_t)length + 1)) != NULL)
	{
		if (FS_fread (text, 1, length, &file) == (size_t)length && !memchr (text, 0, length))
		{
			text[length] = 0;
			valid = Desc_Parse (text);
		}
		free (text);
	}
	FS_fclose (&file);
	if (!valid)
		Con_Warning ("descriptions: ignoring invalid %s\n", DESC_PATH);
}

static const desc_t *Desc_Find (const char *name)
{
	int low = 0, high;

	if (!name || !*name)
		return NULL;
	Desc_LoadOnce ();
	high = desc_count;
	while (low < high)
	{
		int mid = low + (high - low) / 2;
		int cmp = q_strcasecmp (descs[mid].name, name);
		if (!cmp)
			return &descs[mid];
		if (cmp < 0)
			low = mid + 1;
		else
			high = mid;
	}
	return NULL;
}

const char *Desc_Short (const char *name)
{
	const desc_t *d = Desc_Find (name);
	return d ? d->shortdesc : NULL;
}

const char *Desc_Long (const char *name)
{
	const desc_t *d = Desc_Find (name);
	return d ? d->longdesc : NULL;
}

int Desc_Count (void)
{
	Desc_LoadOnce ();
	return desc_count;
}

qboolean Desc_Get (int index, const char **name, const char **shortdesc, const char **longdesc)
{
	Desc_LoadOnce ();
	if (index < 0 || index >= desc_count)
		return false;
	if (name)
		*name = descs[index].name;
	if (shortdesc)
		*shortdesc = descs[index].shortdesc;
	if (longdesc)
		*longdesc = descs[index].longdesc;
	return true;
}

/*
============
Desc_Describe_f

describe <name> : the full description of a cvar, command or startup option
============
*/
static void Desc_Describe_f (void)
{
	const char *name = Cmd_Argv (1);
	const desc_t *d;
	const cvarhist_t *hist = NULL;
	char histline[160];

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("describe <name> : print the full description of a cvar or command\n");
		return;
	}
	d = Desc_Find (name);
	if (Cvar_FindVar (name))
		hist = CvarHist_Find (name, CVARHIST_CVAR);
	else if (Cmd_Exists (name) && !Cmd_IsReservedName (name))
		hist = CvarHist_Find (name, CVARHIST_CMD);
	if (!hist)
		hist = CvarHist_Find (name, CVARHIST_ANY);

	if (!d && !hist)
	{
		if (!desc_count)
			Con_Printf ("descriptions are unavailable (%s missing from qssm.pak)\n", DESC_PATH);
		else
			Con_Printf ("no description for \"%s\" (try apropos %s)\n", name, name);
		return;
	}
	Con_Printf ("\n");
	Con_Printf ("\2%s\n", d ? d->name : hist->name);	// leading \2 prints the name in colored text
	if (d)
		Con_Printf ("%s\n", d->longdesc);
	else
		Con_Printf ("(no description available yet)\n");
	if (hist)
	{
		CvarHist_FormatDescribeLine (hist, histline, sizeof (histline));
		if (histline[0])
			Con_Printf ("%s\n", histline);
	}
	Con_Printf ("\n");
}

static void Desc_Describe_Completion_f (const char *partial)
{
	int i;

	if (Cmd_Argc () != 2)
		return;
	Desc_LoadOnce ();
	for (i = 0; i < desc_count; i++)
	{
		const char *name = descs[i].name;
		// the same names apropos lists, plus startup options ("-condebug")
		if (Cvar_FindVar (name) || (Cmd_Exists (name) ? !Cmd_IsReservedName (name) : name[0] == '-'))
			Con_AddToTabList (name, partial, NULL, NULL);
	}
}

void Desc_Init (void)
{
	cmd_function_t *cmd = Cmd_AddCommand ("describe", Desc_Describe_f);
	if (cmd)
		cmd->completion = Desc_Describe_Completion_f;
}
