/*
 * jumplist_win.c -- the taskbar button's jump list: recent servers, bookmarks
 * and mods, like the macOS Dock menu (macOS/Sources/Shared/QSSDockMenuContent.m).
 *
 * Explorer keeps the list and shows it whether or not the game is running.
 * Each entry starts the game anew with +connect or -game.
 *
 * Copyright (C) 2026 QSS-M team
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <propsys.h>

#include "quakedef.h"
#include "net_hostname_cache.h"
#include <SDL3/SDL.h>

#define JUMPLIST_ENTRIES	10	// Windows shows 10 in all unless the user raised it
#define JUMPLIST_ARGS		1024	// longest argument string a shell link is sure to keep
#define JUMPLIST_REMOVED	32
#define JUMPLIST_HIDDEN		64
#define JUMPLIST_DELAY		3.0	// seconds from a change, or from startup, to the update
#define JUMPLIST_QUIT_WAIT	1000	// ms
#define JUMPLIST_FILE		"jumplist.txt"
#define JUMPLIST_TIME		21	// "2026-12-27T15:00:00Z"

typedef enum
{
	JUMPLIST_RECENT,
	JUMPLIST_BOOKMARKS,
	JUMPLIST_MODS,
	JUMPLIST_CATEGORIES
} jumplist_category_t;

static const wchar_t *const jumplist_headings[JUMPLIST_CATEGORIES] =
	{ L"Recent servers", L"Bookmarks", L"Mods" };

typedef struct
{
	wchar_t	title[NET_NAMELEN + 1];
	wchar_t	tip[NET_NAMELEN + 8];
	wchar_t	args[JUMPLIST_ARGS];
} jumplist_entry_t;

/* Everything the worker needs, so that it never touches engine state. */
typedef struct
{
	wchar_t			exe[MAX_PATH * 4];
	wchar_t			dir[MAX_PATH * 4];
	jumplist_entry_t	entries[JUMPLIST_CATEGORIES][JUMPLIST_ENTRIES];
	int			count[JUMPLIST_CATEGORIES];

	wchar_t			removed[JUMPLIST_REMOVED][JUMPLIST_ARGS];	// what the user took off the list
	int			num_removed;
	char			time[JUMPLIST_TIME];	// when this was collected
	qboolean		shown;		// Windows took the list
	qboolean		complete;	// with every category, so it has forgotten the removals
	SDL_AtomicInt		done;
} jumplist_job_t;

/* Kept in id1/backups. Windows reports a removed entry only once, so it has to
   be remembered here until the player uses that server or mod again. */
typedef struct
{
	char	time[JUMPLIST_TIME];
	char	args[JUMPLIST_ARGS];
} jumplist_hidden_t;

typedef struct
{
	char	time[JUMPLIST_TIME];
	char	name[MAX_QPATH];
} jumplist_mod_t;

static jumplist_hidden_t	jumplist_hidden[JUMPLIST_HIDDEN];	// newest first
static int			jumplist_num_hidden;
static jumplist_mod_t		jumplist_used[JUMPLIST_ENTRIES];	// newest first
static int			jumplist_num_used;
static char			jumplist_games[1024];		// the game dirs last recorded as used
static qboolean			jumplist_unsaved;		// memory is newer than the file

static jumplist_job_t	*jumplist_job;
static SDL_Thread	*jumplist_thread;
static char		jumplist_started[JUMPLIST_TIME];
static char		jumplist_shown[JUMPLIST_TIME];	// what the user sees dates from then
static char		jumplist_game_time[JUMPLIST_TIME];	// when the game dirs last changed
static double		jumplist_due = JUMPLIST_DELAY;
static qboolean		jumplist_dirty = true;		// every run refreshes the list once
static qboolean		jumplist_changed;		// by the player, so worth writing before quitting
static qboolean		jumplist_scan_mods = true;
static char		jumplist_mods[JUMPLIST_ENTRIES][MAX_QPATH];
static int		jumplist_num_mods;
static qboolean		jumplist_closed;

/*
==============================================================================

WORKER

==============================================================================
*/

/* Splits the slots evenly, handing what one category can't fill to the others. */
static void JumpList_Share (const int *count, int slots, int *share)
{
	int i;
	qboolean gave;

	memset (share, 0, sizeof(*share) * JUMPLIST_CATEGORIES);
	do
	{
		gave = false;
		for (i = 0; i < JUMPLIST_CATEGORIES && slots > 0; i++)
		{
			if (share[i] >= count[i])
				continue;
			share[i]++;
			slots--;
			gave = true;
		}
	} while (gave);
}

static void JumpList_ReadRemoved (jumplist_job_t *job, IObjectArray *removed)
{
	UINT i, count = 0;

	if (FAILED(IObjectArray_GetCount (removed, &count)))
		return;
	for (i = 0; i < count && job->num_removed < JUMPLIST_REMOVED; i++)
	{
		wchar_t *args = job->removed[job->num_removed];
		IShellLinkW *link = NULL;

		if (FAILED(IObjectArray_GetAt (removed, i, &IID_IShellLinkW, (void **)&link)) || !link)
			continue;
		if (SUCCEEDED(IShellLinkW_GetArguments (link, args, JUMPLIST_ARGS)) && args[0])
			job->num_removed++;
		IShellLinkW_Release (link);
	}
}

static void JumpList_DropRemoved (jumplist_job_t *job)
{
	int c, i, j, kept;

	for (c = 0; c < JUMPLIST_CATEGORIES; c++)
	{
		for (i = kept = 0; i < job->count[c]; i++)
		{
			for (j = 0; j < job->num_removed; j++)
				if (!wcscmp (job->entries[c][i].args, job->removed[j]))
					break;
			if (j < job->num_removed)
				continue;
			if (kept != i)
				job->entries[c][kept] = job->entries[c][i];
			kept++;
		}
		job->count[c] = kept;
	}
}

static IShellLinkW *JumpList_CreateLink (const jumplist_job_t *job, const jumplist_entry_t *entry)
{
	/* System.Title, spelled out because not every SDK library exports PKEY_Title */
	static const PROPERTYKEY title_key =
		{{0xf29f85e0, 0x4ff9, 0x1068, {0xab, 0x91, 0x08, 0x00, 0x2b, 0x27, 0xb3, 0xd9}}, 2};
	IShellLinkW *link = NULL;
	IPropertyStore *store = NULL;
	PROPVARIANT title;
	HRESULT hr;

	hr = CoCreateInstance (&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link);
	if (FAILED(hr) || !link)
		return NULL;

	hr = IShellLinkW_SetPath (link, job->exe);
	if (SUCCEEDED(hr))
		hr = IShellLinkW_SetArguments (link, entry->args);
	if (SUCCEEDED(hr))
		hr = IShellLinkW_SetWorkingDirectory (link, job->dir);
	if (SUCCEEDED(hr))
		hr = IShellLinkW_SetIconLocation (link, job->exe, 0);
	if (SUCCEEDED(hr))
		hr = IShellLinkW_SetDescription (link, entry->tip);
	if (SUCCEEDED(hr))
		hr = IShellLinkW_QueryInterface (link, &IID_IPropertyStore, (void **)&store);
	if (SUCCEEDED(hr))
	{
		memset (&title, 0, sizeof(title));
		title.vt = VT_LPWSTR;
		title.pwszVal = (LPWSTR)entry->title;	/* SetValue copies it */
		hr = IPropertyStore_SetValue (store, &title_key, &title);
		if (SUCCEEDED(hr))
			hr = IPropertyStore_Commit (store);
		IPropertyStore_Release (store);
	}
	if (FAILED(hr))
	{
		IShellLinkW_Release (link);
		return NULL;
	}
	return link;
}

static HRESULT JumpList_AppendCategory (const jumplist_job_t *job, ICustomDestinationList *list,
	jumplist_category_t category, int count)
{
	IObjectCollection *collection = NULL;
	IObjectArray *array = NULL;
	UINT added = 0;
	HRESULT hr;
	int i;

	hr = CoCreateInstance (&CLSID_EnumerableObjectCollection, NULL, CLSCTX_INPROC_SERVER,
		&IID_IObjectCollection, (void **)&collection);
	if (FAILED(hr))
		return hr;

	for (i = 0; i < count; i++)
	{
		IShellLinkW *link = JumpList_CreateLink (job, &job->entries[category][i]);

		if (!link)
			continue;
		if (SUCCEEDED(IObjectCollection_AddObject (collection, (IUnknown *)link)))
			added++;
		IShellLinkW_Release (link);
	}

	if (added)	/* an empty category is an error */
	{
		hr = IObjectCollection_QueryInterface (collection, &IID_IObjectArray, (void **)&array);
		if (SUCCEEDED(hr))
		{
			hr = ICustomDestinationList_AppendCategory (list, jumplist_headings[category], array);
			IObjectArray_Release (array);
		}
	}
	IObjectCollection_Release (collection);
	return hr;
}

/* The list must carry the same ID as the taskbar button. Without an explicit
   one, Windows derives both from the executable. */
static HRESULT JumpList_SetAppID (ICustomDestinationList *list)
{
	typedef HRESULT (WINAPI *getappid_t) (PWSTR *);
	HMODULE shell32 = GetModuleHandleW (L"shell32.dll");
	getappid_t getappid = shell32 ? (getappid_t)(void *)GetProcAddress (shell32,
		"GetCurrentProcessExplicitAppUserModelID") : NULL;
	PWSTR id = NULL;
	HRESULT hr = S_OK;

	if (getappid && SUCCEEDED(getappid (&id)) && id)
	{
		hr = ICustomDestinationList_SetAppID (list, id);
		CoTaskMemFree (id);
	}
	return hr;
}

static void JumpList_Build (jumplist_job_t *job)
{
	ICustomDestinationList *list = NULL;
	IObjectArray *removed = NULL;
	int share[JUMPLIST_CATEGORIES];
	UINT slots = 0;
	int i;

	if (FAILED(CoCreateInstance (&CLSID_DestinationList, NULL, CLSCTX_INPROC_SERVER,
		&IID_ICustomDestinationList, (void **)&list)) || !list)
		return;	/* older than Windows 7 */

	if (FAILED(JumpList_SetAppID (list)) ||
		FAILED(ICustomDestinationList_BeginList (list, &slots, &IID_IObjectArray, (void **)&removed)))
	{
		ICustomDestinationList_Release (list);
		return;
	}

	/* Offering a removed entry again fails its whole category. */
	if (removed)
	{
		JumpList_ReadRemoved (job, removed);
		IObjectArray_Release (removed);
		JumpList_DropRemoved (job);
	}

	JumpList_Share (job->count, slots ? (int)q_min((unsigned int)slots, (unsigned int)(JUMPLIST_ENTRIES * JUMPLIST_CATEGORIES)) :
		JUMPLIST_ENTRIES, share);
	job->complete = true;
	for (i = 0; i < JUMPLIST_CATEGORIES; i++)
	{
		/* Refused when the user turned off recent items in Windows' privacy
		   settings. The list is still committed, which empties it. */
		if (share[i] && FAILED(JumpList_AppendCategory (job, list, (jumplist_category_t)i, share[i])))
			job->complete = false;
	}
	job->shown = SUCCEEDED(ICustomDestinationList_CommitList (list));
	ICustomDestinationList_Release (list);
}

static int SDLCALL JumpList_Thread (void *data)
{
	jumplist_job_t *job = (jumplist_job_t *)data;

	if (SUCCEEDED(CoInitializeEx (NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
	{
		JumpList_Build (job);
		CoUninitialize ();
	}
	SDL_SetAtomicInt (&job->done, 1);
	return 0;
}

/*
==============================================================================

REMEMBERED STATE

==============================================================================
*/

/* Like the server history's timestamps, so that the two compare as text. */
static void JumpList_FormatTime (const SYSTEMTIME *time, char *out)
{
	q_snprintf (out, JUMPLIST_TIME, "%04d-%02d-%02dT%02d:%02d:%02dZ", time->wYear % 10000,
		time->wMonth, time->wDay, time->wHour, time->wMinute, time->wSecond);
}

static void JumpList_Now (char *out)
{
	SYSTEMTIME now;

	GetSystemTime (&now);
	JumpList_FormatTime (&now, out);
}

/* From the process itself, as +connect is recorded before the first frame ends. */
static void JumpList_StartTime (char *out)
{
	FILETIME created, exited, kernel, user;
	SYSTEMTIME time;

	if (GetProcessTimes (GetCurrentProcess (), &created, &exited, &kernel, &user) &&
		FileTimeToSystemTime (&created, &time))
		JumpList_FormatTime (&time, out);
	else
		JumpList_Now (out);
}

/* Read again before every use: another instance may have changed it, since
   every entry starts one. */
static void JumpList_LoadState (void)
{
	char path[MAX_OSPATH], line[JUMPLIST_ARGS + 64];
	FILE *f;

	if (jumplist_unsaved || !COM_BackupsFilePath (path, sizeof(path), JUMPLIST_FILE, NULL))
		return;
	f = fopen (path, "r");
	if (!f)
		return;
	jumplist_num_hidden = jumplist_num_used = 0;

	/* "hidden <time> <arguments>" or "used <time> <mod>" */
	while (fgets (line, sizeof(line), f))
	{
		char *time, *text;

		line[strcspn (line, "\r\n")] = '\0';
		time = strchr (line, ' ');
		text = time ? strchr (time + 1, ' ') : NULL;
		if (!text || text - time != JUMPLIST_TIME || !text[1])
			continue;
		*time++ = '\0';
		*text++ = '\0';

		if (!strcmp (line, "hidden") && jumplist_num_hidden < JUMPLIST_HIDDEN)
		{
			jumplist_hidden_t *hidden = &jumplist_hidden[jumplist_num_hidden++];
			q_strlcpy (hidden->time, time, sizeof(hidden->time));
			q_strlcpy (hidden->args, text, sizeof(hidden->args));
		}
		else if (!strcmp (line, "used") && jumplist_num_used < JUMPLIST_ENTRIES)
		{
			jumplist_mod_t *used = &jumplist_used[jumplist_num_used++];
			q_strlcpy (used->time, time, sizeof(used->time));
			q_strlcpy (used->name, text, sizeof(used->name));
		}
	}
	fclose (f);
}

static void JumpList_SaveState (void)
{
	char path[MAX_OSPATH], temp[MAX_OSPATH];
	FILE *f;
	int i;
	qboolean okay;

	jumplist_unsaved = true;
	if (!COM_BackupsFilePath (path, sizeof(path), JUMPLIST_FILE, NULL))
		return;
	if ((size_t)q_snprintf (temp, sizeof(temp), "%s.tmp.%lu", path,
		(unsigned long)GetCurrentProcessId ()) >= sizeof(temp))
		return;
	f = fopen (temp, "w");
	if (!f)
		return;
	for (i = 0; i < jumplist_num_hidden; i++)
		fprintf (f, "hidden %s %s\n", jumplist_hidden[i].time, jumplist_hidden[i].args);
	for (i = 0; i < jumplist_num_used; i++)
		fprintf (f, "used %s %s\n", jumplist_used[i].time, jumplist_used[i].name);
	okay = !ferror (f);
	if (fclose (f) != 0)
		okay = false;
	if (okay && MoveFileExA (temp, path, MOVEFILE_REPLACE_EXISTING))
		jumplist_unsaved = false;
	else
		remove (temp);
}

static void JumpList_Hide (const char *args, const char *time)
{
	int i;

	for (i = 0; i < jumplist_num_hidden; i++)
		if (!strcmp (jumplist_hidden[i].args, args))
			break;
	if (i == jumplist_num_hidden && jumplist_num_hidden < JUMPLIST_HIDDEN)
		jumplist_num_hidden++;
	if (i == JUMPLIST_HIDDEN)
		i--;	/* full: forget the oldest */
	memmove (jumplist_hidden + 1, jumplist_hidden, sizeof(*jumplist_hidden) * i);
	q_strlcpy (jumplist_hidden[0].args, args, sizeof(jumplist_hidden[0].args));
	q_strlcpy (jumplist_hidden[0].time, time, sizeof(jumplist_hidden[0].time));
}

/* last_used is empty if it is not known. */
static qboolean JumpList_IsHidden (const char *args, const char *last_used)
{
	int i;

	for (i = 0; i < jumplist_num_hidden; i++)
		if (!strcmp (jumplist_hidden[i].args, args))
			return strcmp (last_used, jumplist_hidden[i].time) < 0;
	return false;
}

static const char *JumpList_ModLastUsed (const char *name)
{
	int i;

	for (i = 0; i < jumplist_num_used; i++)
		if (!q_strcasecmp (jumplist_used[i].name, name))
			return jumplist_used[i].time;
	return "";
}

static void JumpList_UseMod (const char *name)
{
	int i;

	for (i = 0; i < jumplist_num_used; i++)
		if (!q_strcasecmp (jumplist_used[i].name, name))
			break;
	if (i == jumplist_num_used && jumplist_num_used < JUMPLIST_ENTRIES)
		jumplist_num_used++;
	if (i == JUMPLIST_ENTRIES)
		i--;
	memmove (jumplist_used + 1, jumplist_used, sizeof(*jumplist_used) * i);
	q_strlcpy (jumplist_used[0].name, name, sizeof(jumplist_used[0].name));
	q_strlcpy (jumplist_used[0].time, jumplist_game_time, sizeof(jumplist_used[0].time));
}

/*
==============================================================================

COLLECTING ENTRIES

==============================================================================
*/

static qboolean JumpList_ToWide (const char *in, wchar_t *out, int size)
{
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, in, -1, out, size) > 0;
}

/* Where to find the game data, then what to do with it. The base directory is
   repeated as given, since the entry also gets this process's directory. */
static qboolean JumpList_FormatArgs (char *out, size_t size, const char *option, const char *value)
{
	int i;

	out[0] = '\0';
	i = COM_CheckParm ("-basedir");
	if (i && i < com_argc - 1 &&
		(!Sys_AppendQuotedArg (out, size, "-basedir") || !Sys_AppendQuotedArg (out, size, com_argv[i + 1])))
		return false;
	for (i = COM_CheckParm ("-basegame"); i && i < com_argc - 1; i = COM_CheckParmNext (i, "-basegame"))
	{
		if (!Sys_AppendQuotedArg (out, size, "-basegame") || !Sys_AppendQuotedArg (out, size, com_argv[i + 1]))
			return false;
	}
	return Sys_AppendQuotedArg (out, size, option) && Sys_AppendQuotedArg (out, size, value);
}

static void JumpList_AddEntry (jumplist_job_t *job, jumplist_category_t category, const char *title,
	const char *option, const char *value, const char *last_used)
{
	jumplist_entry_t *entry;
	char args[JUMPLIST_ARGS], text[NET_NAMELEN + 8];

	if (job->count[category] >= JUMPLIST_ENTRIES)
		return;
	if (!JumpList_FormatArgs (args, sizeof(args), option, value) || JumpList_IsHidden (args, last_used))
		return;

	entry = &job->entries[category][job->count[category]];
	q_snprintf (text, sizeof(text), "%s %s", category == JUMPLIST_MODS ? "Play" : "Join", value);
	if (!JumpList_ToWide (args, entry->args, countof(entry->args)) ||
		!JumpList_ToWide (text, entry->tip, countof(entry->tip)))
		return;

	/* The shell takes a leading @ for the name of a string resource. */
	q_snprintf (text, sizeof(text), "%s%s", title[0] == '@' ? " " : "", title);
	if (!JumpList_ToWide (text, entry->title, countof(entry->title)) &&
		!JumpList_ToWide (value, entry->title, countof(entry->title)))
		return;
	job->count[category]++;
}

/* An alias is only shown, but one that isn't plain text is no use for that. If
   the stored record was too long to keep whole, it comes back unparsed. */
static qboolean JumpList_AliasOkay (const char *alias)
{
	if (!alias[0] || !strncmp (alias, "{\"alias\":", 9))
		return false;
	for (; *alias; alias++)
		if ((unsigned char)*alias < 0x20 || *alias == 0x7f)
			return false;
	return true;
}

/* The one before end that is the same server, perhaps written differently. */
static const filelist_item_t *JumpList_FindServer (const filelist_item_t *item, const filelist_item_t *end,
	const char *address)
{
	for (; item && item != end; item = item->next)
		if (NET_HostnameCache_AddressesMatch (item->name, address, net_hostport))
			return item;
	return NULL;
}

static void JumpList_AddServers (jumplist_job_t *job)
{
	const filelist_item_t *item, *used;
	char dir[MAX_OSPATH];
	int pass;

	/* Loading the lists quits the game if this can't be made, as on a read-only
	   install. Without it there are none. */
	q_snprintf (dir, sizeof(dir), "%s/id1/backups", com_basedir);
	if (!(Sys_FileType (dir) & FS_ENT_DIRECTORY))
		return;
	ServerList_Init ();
	BookmarksList_Init ();

	/* A server must not be listed twice, and a bookmark has the better name. */
	for (item = serverlist; item && job->count[JUMPLIST_RECENT] < JUMPLIST_ENTRIES; item = item->next)
	{
		if (ServerHistory_ValidAddress (item->name) &&
			!JumpList_FindServer (bookmarkslist, NULL, item->name) &&
			!JumpList_FindServer (serverlist, item, item->name))
			JumpList_AddEntry (job, JUMPLIST_RECENT, item->name, "+connect", item->name, item->data);
	}

	for (pass = 0; pass < 2; pass++)	/* pinned ones first */
	{
		for (item = bookmarkslist; item; item = item->next)
		{
			char alias[BOOKMARK_DATA_LENGTH];
			qboolean pinned;

			BookmarkData_Parse (item->data, alias, sizeof(alias), &pinned);
			if (pinned != (pass == 0) || !ServerHistory_ValidAddress (item->name))
				continue;
			used = JumpList_FindServer (serverlist, NULL, item->name);
			JumpList_AddEntry (job, JUMPLIST_BOOKMARKS, JumpList_AliasOkay (alias) ? alias : item->name,
				"+connect", item->name, used ? used->data : "");
		}
	}
}

static qboolean JumpList_ModNameOkay (const char *name)
{
	const char *c;

	if (!name[0] || !strcmp (name, ".") || !q_strcasecmp (name, GAMENAME) || strlen (name) >= MAX_QPATH ||
		name[0] == '-' || name[0] == '+' || strstr (name, "..") || strpbrk (name, "/\\:;\"'"))
		return false;
	for (c = name; *c; c++)
	{
		if ((unsigned char)*c < 0x20 || *c == 0x7f)
			return false;
		/* Directory names come in the ANSI code page but arguments arrive as
		   UTF-8, so the game wouldn't find one that differs between the two. */
		if ((unsigned char)*c >= 0x80 && GetACP () != CP_UTF8)
			return false;
	}
	return true;
}

static void JumpList_AddMod (const char *name)
{
	char args[JUMPLIST_ARGS];
	int i;

	if (jumplist_num_mods >= JUMPLIST_ENTRIES || !JumpList_ModNameOkay (name))
		return;
	for (i = 0; i < jumplist_num_mods; i++)
		if (!q_strcasecmp (jumplist_mods[i], name))
			return;
	if (!JumpList_FormatArgs (args, sizeof(args), "-game", name) ||
		JumpList_IsHidden (args, JumpList_ModLastUsed (name)) ||
		!COM_GameDirNameHasPlayableContent (name))
		return;
	q_strlcpy (jumplist_mods[jumplist_num_mods++], name, sizeof(jumplist_mods[0]));
}

/* The ones played last, then the rest by name. Looking into the directories
   takes a moment, so it is done only when the answer may have changed. */
static void JumpList_ScanMods (void)
{
	const filelist_item_t *item;
	int i;

	Modlist_Init ();
	jumplist_num_mods = 0;
	for (i = 0; i < jumplist_num_used; i++)
		JumpList_AddMod (jumplist_used[i].name);
	for (item = modlist; item && jumplist_num_mods < JUMPLIST_ENTRIES; item = item->next)
		JumpList_AddMod (item->name);
}

static void JumpList_NoteGame (void)
{
	const char *games = COM_GetGameNames (false);
	char names[sizeof(jumplist_games)], *name, *next;

	if (!strcmp (games, jumplist_games))
		return;
	q_strlcpy (jumplist_games, games, sizeof(jumplist_games));
	jumplist_scan_mods = true;

	q_strlcpy (names, games, sizeof(names));
	for (name = names; name; name = next)
	{
		next = strchr (name, ';');
		if (next)
			*next++ = '\0';
		if (name[0] && JumpList_ModNameOkay (name))
			JumpList_UseMod (name);
	}
	JumpList_SaveState ();
}

/*
==============================================================================

UPDATES

==============================================================================
*/

static void JumpList_Start (void)
{
	jumplist_job_t *job;
	DWORD len;
	int i;

	jumplist_dirty = jumplist_changed = false;
	JumpList_LoadState ();
	if (jumplist_unsaved)
		JumpList_SaveState ();

	job = (jumplist_job_t *)calloc (1, sizeof(*job));
	if (!job)
		return;
	len = GetModuleFileNameW (NULL, job->exe, countof(job->exe));
	if (!len || len >= countof(job->exe))
	{
		free (job);
		return;
	}
	len = GetCurrentDirectoryW (countof(job->dir), job->dir);
	if (!len || len >= countof(job->dir))
	{
		free (job);
		return;
	}

	JumpList_Now (job->time);
	JumpList_NoteGame ();
	if (jumplist_scan_mods)
	{
		jumplist_scan_mods = false;
		JumpList_ScanMods ();
	}
	JumpList_AddServers (job);
	for (i = 0; i < jumplist_num_mods; i++)
		JumpList_AddEntry (job, JUMPLIST_MODS, jumplist_mods[i], "-game", jumplist_mods[i],
			JumpList_ModLastUsed (jumplist_mods[i]));

	jumplist_thread = SDL_CreateThread (JumpList_Thread, "jumplist", job);
	if (jumplist_thread)
		jumplist_job = job;
	else
		free (job);
}

static void JumpList_Finish (void)
{
	jumplist_job_t *job = jumplist_job;
	char args[JUMPLIST_ARGS * 3];
	int i;

	SDL_WaitThread (jumplist_thread, NULL);
	jumplist_thread = NULL;
	jumplist_job = NULL;

	if (job->num_removed)
		JumpList_LoadState ();

	/* Windows doesn't say when an entry was removed, only that it was since the
	   last list, or in the first update before the game started. Dating it to
	   then lets anything used later come back. */
	for (i = 0; i < job->num_removed; i++)
	{
		if (WideCharToMultiByte (CP_UTF8, 0, job->removed[i], -1, args, sizeof(args), NULL, NULL) > 0 &&
			strlen (args) < JUMPLIST_ARGS)
			JumpList_Hide (args, jumplist_shown);
	}
	if (job->shown)
		q_strlcpy (jumplist_shown, job->time, sizeof(jumplist_shown));
	if (job->num_removed)
	{
		JumpList_SaveState ();
		jumplist_scan_mods = true;
		/* Fill the gap, or bring back what was used since. Windows has now
		   forgotten the removal, so this happens once. */
		if (job->shown && job->complete)
		{
			jumplist_dirty = true;
			jumplist_due = realtime + JUMPLIST_DELAY;
		}
	}
	free (job);
}

void JumpList_Changed (qboolean mods)
{
	jumplist_dirty = jumplist_changed = true;
	jumplist_due = realtime + JUMPLIST_DELAY;
	if (mods)
	{
		jumplist_scan_mods = true;
		JumpList_Now (jumplist_game_time);
	}
}

void JumpList_Frame (void)
{
	if (jumplist_closed)
		return;
	if (!jumplist_started[0])
	{
		JumpList_StartTime (jumplist_started);
		q_strlcpy (jumplist_shown, jumplist_started, sizeof(jumplist_shown));
		q_strlcpy (jumplist_game_time, jumplist_started, sizeof(jumplist_game_time));
	}

	if (jumplist_job)
	{
		if (SDL_GetAtomicInt (&jumplist_job->done))
			JumpList_Finish ();
		return;
	}
	if (jumplist_dirty && realtime >= jumplist_due && !cls.timedemo)
		JumpList_Start ();
}

void JumpList_Shutdown (void)
{
	Uint64 deadline = SDL_GetTicks () + JUMPLIST_QUIT_WAIT;

	if (jumplist_closed || !jumplist_started[0])
		return;
	jumplist_closed = true;

	/* the mod it was started with, if it quits before the first update */
	if (strcmp (COM_GetGameNames (false), jumplist_games))
		jumplist_changed = true;

	/* A stuck shell must not keep the game from quitting. */
	for (;;)
	{
		while (jumplist_job && !SDL_GetAtomicInt (&jumplist_job->done))
		{
			if (SDL_GetTicks () >= deadline)
				return;
			SDL_Delay (5);
		}
		if (jumplist_job)
			JumpList_Finish ();
		if (!jumplist_changed)
			return;
		JumpList_Start ();
	}
}
