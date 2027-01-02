/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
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
// cmd.c -- Quake script command processing module

#include "quakedef.h"
#include "q_ctype.h"
#include "cfgfile.h" // woods #cfgconvert

cvar_t	cl_nopext = {"cl_nopext","0",CVAR_NONE};	//Spike -- prevent autodetection of protocol extensions, so that servers fall back to only their base protocol (without needing to reconfigure the server. Requires reconnect.
cvar_t	cmd_warncmd = {"cl_warncmd","1",CVAR_NONE};	//Spike -- prevent autodetection of protocol extensions, so that servers fall back to only their base protocol (without needing to reconfigure the server. Requires reconnect.
cvar_t	cl_aliasoverlap = {"cl_aliasoverlap","1",CVAR_NONE}; //Spike -- Rename new aliases if they would override cvar names.

void Cmd_ForwardToServer (void);

typedef struct cmdalias_s
{
	struct cmdalias_s	*next;
	char	name[MAX_ALIAS_NAME];
	char	*value;
	qboolean	untrusted;	// woods #remotecmd -- defined by a server or CSQC
} cmdalias_t;

cmdalias_t	*cmd_alias;

qboolean	cmd_wait;

extern qboolean ctrlpressed; // woods #saymodifier

//=============================================================================

/*
============
Cmd_Wait_f

Causes execution of the remainder of the command buffer to be delayed until
next frame.  This allows commands like:
bind g "impulse 5 ; +attack ; wait ; -attack ; impulse 2"
============
*/
void Cmd_Wait_f (void)
{
	cmd_wait = true;
}

/*
===============
Cmd_CfgMarker_f -- woods - Skip apropos text for unknown commands executed from config (ironwail)
===============
*/
static qboolean in_cfg_exec = false;
static void Cmd_CfgMarker_f(void)
{
	in_cfg_exec = false;
}

/*
=============================================================================

						COMMAND BUFFER

=============================================================================
*/

sizebuf_t	cmd_text;
static byte	*cmd_text_untrusted;	// woods #remotecmd -- one origin mark per cmd_text byte
static int	cmd_untrusted_depth;	// > 0 while server/CSQC-originated commands run

/*
============
Cmd_IsUntrusted -- woods #remotecmd

CSQC is server-supplied code, so anything it queues or changes is untrusted
too. The command buffer itself always runs with no QC VM active.
============
*/
qboolean Cmd_IsUntrusted (void)
{
	return cmd_untrusted_depth > 0 || (qcvm && qcvm == &cl.qcvm);
}

int Cmd_EnterUntrusted (void)
{
	return cmd_untrusted_depth++;
}

void Cmd_LeaveUntrusted (int previous)
{
	cmd_untrusted_depth = previous;
}

void Cmd_ResetUntrusted (void)
{
	cmd_untrusted_depth = 0;
}

/*
============
Cbuf_Init
============
*/
void Cbuf_Init (void)
{
	SZ_Alloc (&cmd_text, CMD_BUFFER_SIZE);
	cmd_text_untrusted = (byte *) Hunk_AllocName (cmd_text.maxsize, "cmd_origin");
}

// Appends raw bytes and their origin marks. Both buffers share cmd_text's
// size, so check before writing either one; the text and marks never diverge.
static qboolean Cbuf_WriteMarked (const void *text, int l, const byte *marks, qboolean untrusted)
{
	if (l < 0 || l >= cmd_text.maxsize - cmd_text.cursize)
		return false;
	if (marks)
		memcpy (cmd_text_untrusted + cmd_text.cursize, marks, l);
	else
		memset (cmd_text_untrusted + cmd_text.cursize, untrusted ? 1 : 0, l);
	SZ_Write (&cmd_text, text, l);
	return true;
}

static void Cbuf_AddTextOrigin (const char *text, int l, qboolean untrusted)
{
	if (!Cbuf_WriteMarked (text, l, NULL, untrusted))
		Con_Printf ("Cbuf_AddText: overflow\n");
}

/*
============
Cbuf_AddText

Adds command text at the end of the buffer
============
*/
void Cbuf_AddText (const char *text)
{
	Cbuf_AddTextOrigin (text, Q_strlen (text), Cmd_IsUntrusted ());
}
void Cbuf_AddTextUntrusted (const char *text)
{
	Cbuf_AddTextOrigin (text, Q_strlen (text), true);
}
void Cbuf_AddTextLenUntrusted (const char *text, int l)
{
	Cbuf_AddTextOrigin (text, l, true);
}


/*
============
Cbuf_InsertText

Adds command text immediately after the current command
Adds a \n to the text
FIXME: actually change the command buffer to do less copying
============
*/
static void Cbuf_InsertTextOrigin (const char *text, qboolean untrusted)
{
	char	*temp;
	byte	*tempmarks;
	int		templen, textlen;

	// woods #remotecmd -- the inserted text, its newline and everything still
	// queued must all fit, or nothing changes. Previously a near-full buffer
	// dropped the inserted text and then hit SZ_Write's fatal overflow.
	textlen = Q_strlen (text);
	templen = cmd_text.cursize;
	if (textlen >= cmd_text.maxsize - 1 - templen)
	{
		Con_Printf ("Cbuf_InsertText: overflow\n");
		return;
	}

// copy off any commands still remaining in the exec buffer
	if (templen)
	{
		temp = (char *) Z_Malloc (templen * 2);
		tempmarks = (byte *) temp + templen;
		Q_memcpy (temp, cmd_text.data, templen);
		Q_memcpy (tempmarks, cmd_text_untrusted, templen);
		SZ_Clear (&cmd_text);
	}
	else
	{
		temp = NULL;	// shut up compiler
		tempmarks = NULL;
	}

// add the entire text of the file
	Cbuf_WriteMarked (text, textlen, NULL, untrusted);
	Cbuf_WriteMarked ("\n", 1, NULL, untrusted);
// add the copied off data
	if (templen)
	{
		Cbuf_WriteMarked (temp, templen, tempmarks, false);
		Z_Free (temp);
	}
}

void Cbuf_InsertText (const char *text)
{
	Cbuf_InsertTextOrigin (text, Cmd_IsUntrusted ());
}

//Spike: for renderer/server isolation
void Cbuf_Waited(void)
{
	cmd_wait = false;
}

/*
============
Cbuf_Execute

Spike: reworked 'wait' for renderer/server rate independance
============
*/
void Cbuf_Execute (void)
{
	int		i;
	char	*text;
	char	line[CMD_EXEC_LINE_SIZE];
	int		quotes, comment;
	qboolean	untrusted;
	int		previous;

	while (cmd_text.cursize && !cmd_wait)
	{
// find a \n or ; line break
		text = (char *)cmd_text.data;

		quotes = 0;
		comment = 0;
		for (i=0 ; i< cmd_text.cursize ; i++)
		{
			if (text[i] == '"')
				quotes++;
			if (text[i] == '/' && text[i+1] == '/')
				comment=true;
			if ( !(quotes&1) && !comment &&  text[i] == ';')
				break;	// don't break if inside a quoted string
			if (text[i] == '\n')
				break;
		}

		if (i > (int)sizeof(line) - 1)
		{
			memcpy (line, text, sizeof(line) - 1);
			line[sizeof(line) - 1] = 0;
		}
		else
		{
			memcpy (line, text, i);
			line[i] = 0;
		}

		// woods #remotecmd -- one untrusted byte makes the whole line untrusted
		untrusted = i > 0 && memchr (cmd_text_untrusted, 1, i) != NULL;

// delete the text from the command buffer and move remaining commands down
// this is necessary because commands (exec, alias) can insert data at the
// beginning of the text buffer

		if (i == cmd_text.cursize)
			cmd_text.cursize = 0;
		else
		{
			i++;
			cmd_text.cursize -= i;
			memmove (text, text + i, cmd_text.cursize);
			memmove (cmd_text_untrusted, cmd_text_untrusted + i, cmd_text.cursize);
		}

// execute the command line
		previous = untrusted ? Cmd_EnterUntrusted () : cmd_untrusted_depth;
		Cmd_ExecuteString (line, src_command);
		Cmd_LeaveUntrusted (previous);
	}
}

/*
==============================================================================

						SCRIPT COMMANDS

==============================================================================
*/

/*
===============
Cmd_StuffCmds_f -- johnfitz -- rewritten to read the "cmdline" cvar, for use with dynamic mod loading

Adds command line parameters as script statements
Commands lead with a +, and continue until a - or another +
quake +prog jctest.qp +cmd amlev1
quake -nosound +cmd amlev1
===============
*/
void Cmd_StuffCmds_f (void)
{
	extern cvar_t cmdline;
	char		*cmds;
	size_t		i, j;
	qboolean	plus;

	cmds = (char *) Q_malloc (strlen (cmdline.string) + 1);

	plus = false;	// On Unix, argv[0] is command name

	for (i = 0, j = 0; cmdline.string[i]; i++)
	{
		if (cmdline.string[i] == '+')
		{
			plus = true;
			if (j > 0)
			{
				cmds[j-1] = ';';
				cmds[j++] = ' ';
			}
		}
		else if (cmdline.string[i] == '-' &&
			(i==0 || cmdline.string[i-1] == ' ')) //johnfitz -- allow hypenated map names with +map
				plus = false;
		else if (plus)
			cmds[j++] = cmdline.string[i];
	}
	cmds[j] = 0;

	Host_RunCvarMigrations ();
	Cbuf_InsertText (cmds);
	free (cmds);
}

/* Quakespasm's customized default.cfg, with modern controls. Used instead of the
 * 1996 one in id1/pak0.pak, and when there is none (2021 re-release). One from
 * a mod, a later pak or a loose file still wins. */
#include "default_cfg.h"

/*
===============
Cmd_Exec_f
===============
*/
void Cmd_Exec_f (void)
{
	const char	*f, *config_f;
	char		config_path[MAX_QPATH];
	qboolean	config_only;
	int		mark;

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("exec <filename> : execute a script file\n");
		return;
	}

	mark = Hunk_LowMark ();
	config_only = COM_ConfigFilePrefersConfigsDir(Cmd_Argv(1));
	f = config_only ? NULL : (const char *)COM_LoadHunkFile (Cmd_Argv(1), NULL);
	if (f && !strcmp(Cmd_Argv(1), "default.cfg") &&
		!q_strcasecmp(com_last_searchpath->gamedir, GAMENAME) &&
		!q_strcasecmp(COM_SkipPath(com_last_searchpath->purename), "pak0.pak"))
	{
		Hunk_FreeToLowMark (mark);
		f = NULL;	/* id's own, see above */
	}
	config_f = NULL;
	if (COM_ConfigFileUsesConfigsDir(Cmd_Argv(1)))
	{
		q_snprintf(config_path, sizeof(config_path), "configs/%s", Cmd_Argv(1));
		config_f = (const char *)COM_LoadHunkFile (config_path, NULL);
	}
	if (!f && !strcmp(Cmd_Argv(1), "default.cfg")) {
		f = default_cfg;	/* see above.. */
	}
	if (!f && !config_f)
	{
		if (cmd_warncmd.value)
			Con_Printf ("couldn't exec %s\n",Cmd_Argv(1));
		return;
	}
	if (cmd_warncmd.value)
	{
		if (f)
			Con_Printf ("execing %s\n",Cmd_Argv(1));
		if (config_f)
			Con_Printf ("execing %s\n",config_path);
	}

	if (!in_cfg_exec) // woods - Skip apropos text for unknown commands executed from config (ironwail)
	{
		in_cfg_exec = true;
		// Note: this will be executed *after* the config
		Cbuf_InsertText("__cfgmarker");
	}

	Cbuf_InsertText ("\n");	//just in case there was no trailing \n.
	if (config_f)
		Cbuf_InsertText (config_f);
	if (f)
		Cbuf_InsertText (f);
	if (f != default_cfg || config_f) {
		Hunk_FreeToLowMark (mark);
	}
}


/*
===============
Cmd_Echo_f

Just prints the rest of the line to the console
===============
*/
void Cmd_Echo_f (void)
{
	int		i;

	for (i=1 ; i<Cmd_Argc() ; i++)
		Con_Printf ("%s ",Cmd_Argv(i));
	Con_Printf ("\n");
}

/*
===============
Cmd_Alias_f -- johnfitz -- rewritten

Creates a new command that executes a command string (possibly ; seperated)
===============
*/
void Cmd_Alias_f (void)
{
	cmdalias_t	*a;
	char		cmd[1024];
	int			i, c, count = 0; // woods #search
	const char	*s;
	qboolean found = false; // woods #search

	switch (Cmd_Argc())
	{
	case 1: //list all aliases
		for (a = cmd_alias, i = 0; a; a=a->next, i++)
			Con_SafePrintf ("   %s: %s", a->name, a->value);
		if (i)
			Con_SafePrintf ("%i alias command(s)\n", i);
		else
			Con_SafePrintf ("no alias commands found\n");
		break;
	case 2: //output current alias string
		for (a = cmd_alias ; a ; a=a->next)
			if (!strcmp(Cmd_Argv(1), a->name))
			{
				Con_Printf("   %s: %s", a->name, a->value);
				found = true;
				break;
			}

		if (!found) // woods -- if exact alias not found, search for substring in all aliases names and values
		{
			char buf[MAX_OSPATH];
			char buf2[MAX_OSPATH];
			const char* search_arg = Cmd_Argv(1);

			for (a = cmd_alias; a; a = a->next)
			{
				const char* nameFound = q_strcasestr(a->name, search_arg);
				const char* valueFound = q_strcasestr(a->value, search_arg);

				if (nameFound || valueFound)
				{
					if (nameFound)
						COM_TintSubstring(a->name, search_arg, buf, sizeof(buf));

					if (valueFound)
						COM_TintSubstring(a->value, search_arg, buf2, sizeof(buf2));

					Con_Printf("   %s: %s", nameFound ? buf : a->name, valueFound ? buf2 : a->value);
					count++;
				}
			}
			if (count > 0)
				Con_Printf("\nexact alias not found. however, %d instance(s) of the search string were found\n", count);
			else
				Con_Printf("\nno alias or instances of the search string found\n");
		}
	
	break;
	default: //set alias string
		s = Cmd_Argv(1);
		if (strlen(s) >= MAX_ALIAS_NAME)
		{
			Con_Printf ("Alias name is too long\n");
			return;
		}

		// check for overlap with a command
		// commands always take precedence over aliases (so mods can't clobber 'quit' etc), 
		// so creating an alias with one of these names is stupid. always try to rename them.
		char final_name[MAX_ALIAS_NAME];
		q_strlcpy(final_name, s, sizeof(final_name));
		if (Cmd_Exists(s) || (!cl_aliasoverlap.value && Cvar_FindVar(s)))
		{ //aliases take precedence over cvars (while cvars can be set via 'set'), so user's choice.
			// Append "_a" to conflicting names
			if (q_strlcat(final_name, "_a", sizeof(final_name)) >= sizeof(final_name))
			{
				Con_Printf("Alias name would be too long after renaming\n");
				return;
			}
			Con_Printf("alias ^m%s^m: renamed to ^m%s^m due to %s conflict\n",
				s, final_name, Cmd_Exists(s) ? "command" : "cvar");
		}

		// if the alias already exists, reuse it
		for (a = cmd_alias ; a ; a=a->next)
		{
			if (!strcmp(final_name, a->name))
			{
				Z_Free (a->value);
				break;
			}
		}

		if (!a)
		{
			a = (cmdalias_t *) Z_Malloc (sizeof(cmdalias_t));
			a->next = cmd_alias;
			cmd_alias = a;
		}
		strcpy (a->name, final_name);

		// copy the rest of the command line
		cmd[0] = 0;		// start out with a null string
		c = Cmd_Argc();
		for (i = 2; i < c; i++)
		{
			q_strlcat (cmd, Cmd_Argv(i), sizeof(cmd));
			if (i != c - 1)
				q_strlcat (cmd, " ", sizeof(cmd));
		}
		if (q_strlcat(cmd, "\n", sizeof(cmd)) >= sizeof(cmd))
		{
			Con_Printf("alias value too long!\n");
			cmd[0] = '\n';	// nullify the string
			cmd[1] = 0;
		}

		a->value = Z_Strdup (cmd);
		a->untrusted = Cmd_IsUntrusted ();	// woods #remotecmd
		break;
	}
}

/*
==============
Alias_Edit_f -- woods #aliasedit

Allows the user to edit an existing alias by placing the alias command
into the console's edit line for modification.
==============
*/
void Alias_Edit_f (void)
{
	int argc = Cmd_Argc();

	if (argc < 2)
	{
		Con_Printf("\nusage:\n");
		Con_Printf("  %s <alias>\n\n", Cmd_Argv(0));
		return;
	}

	const char* alias_name = Cmd_Argv(1);

	cmdalias_t* current_alias = cmd_alias;
	while (current_alias != NULL)
	{
		if (strcmp(alias_name, current_alias->name) == 0)
		{
			break; // Alias found
		}
		current_alias = current_alias->next;
	}

	if (current_alias == NULL)
	{
		Con_Printf("\nno alias named \"%s\" found\n\n", alias_name);
		return;
	}

	char alias_value_cleaned[MAXCMDLINE]; // Prepare a buffer to store the cleaned alias value

	q_snprintf(alias_value_cleaned, sizeof(alias_value_cleaned), "%s", current_alias->value);

	size_t alias_len = strlen(alias_value_cleaned); // Remove the trailing newline character if present
	if (alias_len > 0 && alias_value_cleaned[alias_len - 1] == '\n')
		alias_value_cleaned[alias_len - 1] = '\0';

	char final_command[MAXCMDLINE]; // Construct the alias command string without the newline
	q_snprintf(final_command, sizeof(final_command), "alias \"%s\" \"%s\"", alias_name, alias_value_cleaned);

	if (edit_line < 0 || (size_t)edit_line >= CMDLINES) // Validate the edit_line index

	{
		Con_Printf("edit line index (%d) is out of bounds. valid range is 0 to %d.\n", edit_line, CMDLINES - 1);
		return;
	}

	// Initialize the edit line with the prompt character ']'
	key_lines[edit_line][0] = ']';
	key_lines[edit_line][1] = '\0';

	q_snprintf(key_lines[edit_line] + 1, sizeof(key_lines[edit_line]) - 1, "%s", final_command);

	key_linepos = strlen(key_lines[edit_line]); // Update the cursor position to the end of the line
}

/*
===============
Cmd_Unalias_f -- johnfitz
===============
*/
void Cmd_Unalias_f (void)
{
	cmdalias_t	*a, *prev;

	switch (Cmd_Argc())
	{
	default:
	case 1:
		Con_Printf("unalias <name> : delete alias\n");
		break;
	case 2:
		prev = NULL;
		for (a = cmd_alias; a; a = a->next)
		{
			if (!strcmp(Cmd_Argv(1), a->name))
			{
				if (prev)
					prev->next = a->next;
				else
					cmd_alias  = a->next;

				Z_Free (a->value);
				Z_Free (a);
				return;
			}
			prev = a;
		}
		Con_Printf ("No alias named %s\n", Cmd_Argv(1));
		break;
	}
}

qboolean Cmd_AliasExists (const char *aliasname)
{
	cmdalias_t *a;
	for (a=cmd_alias ; a ; a=a->next)
	{
		if (!q_strcasecmp (aliasname, a->name))
			return true;
	}
	return false;
}

const char *Cmd_GetAliasValue (const char *aliasname)
{
	cmdalias_t *a;

	for (a=cmd_alias ; a ; a=a->next)
	{
		if (!q_strcasecmp (aliasname, a->name))
			return a->value;
	}
	return NULL;
}

/*
===============
Cmd_Unaliasall_f -- johnfitz
===============
*/
void Cmd_Unaliasall_f (void)
{
	cmdalias_t	*blah;

	while (cmd_alias)
	{
		blah = cmd_alias->next;
		Z_Free(cmd_alias->value);
		Z_Free(cmd_alias);
		cmd_alias = blah;
	}
}

/*
===============
Alias_WriteAliases - woods #serveralias

Writes all non-server aliases to a file as:
  alias <name> "<value>"

1. Outputs "unaliasall."
2. Categorizes '+' (key press), '-' (key release), and other aliases.
3. Filters out server aliases, sorts and pairs '+'/'-' aliases, then writes all aliases without trailing newlines.

===============
*/

#define MAX_ALIASES 1024
#define MAX_ALIAS_VALUE 1024

static qboolean Alias_NameCollides(const char* name)
{
	return (Cmd_Exists(name) || Cvar_FindVar(name));
}

qboolean IsServerAlias(const char* name, server_alias_t* server_aliases) 
{
	server_alias_t* sa;
	for (sa = server_aliases; sa; sa = sa->next) {
		if (strcmp(name, sa->name) == 0) {
			return true;
		}
	}
	return false;
}

void RemoveTrailingNewline(char* str)
{
	size_t len = strlen(str);
	while (len > 0 && (str[len - 1] == '\n' || str[len - 1] == '\r')) 
	{
		str[len - 1] = '\0';
		len--;
	}
}

// the player's own aliases, as opposed to ones a server defined
static qboolean Alias_IsOwn(const cmdalias_t* alias)
{
	extern server_alias_t* server_aliases;

	return alias->value[0] != '\0' && !alias->untrusted && !IsServerAlias(alias->name, server_aliases); // woods #remotecmd
}

// woods #cfghistory -- calls fn with each of the player's aliases, whether or not
// cfg_save_aliases would save it, with its value as config.cfg writes it
void Alias_ForEachOwn(void (*fn)(const char* name, const char* value, void* data), void* data)
{
	cmdalias_t* alias;
	char value[MAX_ALIAS_VALUE];

	for (alias = cmd_alias; alias; alias = alias->next)
	{
		if (!Alias_IsOwn(alias))
			continue;
		q_strlcpy(value, alias->value, sizeof(value));
		RemoveTrailingNewline(value);
		fn(alias->name, value, data);
	}
}

int CompareAliases(const void* a, const void* b) 
{
	cmdalias_t* alias_a = *(cmdalias_t**)a;
	cmdalias_t* alias_b = *(cmdalias_t**)b;
	return q_strcasecmp(alias_a->name, alias_b->name);
}

// woods #cfgcomments -- writes one alias line, keeping any user comments attached to it
static void Alias_WriteOne(FILE* f, const char* name, const char* value)
{
	Config_BeginEntry(f, "alias", name);
	fprintf(f, "alias \"%s\" \"%s\"", name, value);
	Config_EndEntry(f, "alias", name);
}

void Alias_WriteAliases(FILE* f) 
{
	cmdalias_t* alias;
	cmdalias_t* plus_aliases[MAX_ALIASES];
	cmdalias_t* minus_aliases[MAX_ALIASES];
	cmdalias_t* other_aliases[MAX_ALIASES];
	int plus_count = 0, minus_count = 0, other_count = 0;
	int i, j;
	extern cmdalias_t* cmd_alias;

	if (!f) {
		fprintf(stderr, "Alias_WriteAliases: Invalid file pointer\n");
		return;
	}

	// Print unaliasall at the top
	Config_BeginEntry(f, "cmd", "unaliasall"); // woods #cfgcomments
	fprintf(f, "unaliasall");
	Config_EndEntry(f, "cmd", "unaliasall");

	// Gather and categorize the aliases
	for (alias = cmd_alias; alias; alias = alias->next) {
		if (alias->value[0] != '\0') {
			if (!Alias_IsOwn(alias)) {
				continue; // Skip server aliases
			}
			if (cfg_save_aliases.value == 1 && Alias_NameCollides(alias->name))
				continue;
			if (alias->name[0] == '+') {
				if (plus_count < MAX_ALIASES) {
					plus_aliases[plus_count++] = alias;
				}
			}
			else if (alias->name[0] == '-') {
				if (minus_count < MAX_ALIASES) {
					minus_aliases[minus_count++] = alias;
				}
			}
			else {
				if (other_count < MAX_ALIASES) {
					other_aliases[other_count++] = alias;
				}
			}
		}
	}

	// Sort each group of aliases alphabetically
	qsort(plus_aliases, plus_count, sizeof(cmdalias_t*), CompareAliases);
	qsort(minus_aliases, minus_count, sizeof(cmdalias_t*), CompareAliases);
	qsort(other_aliases, other_count, sizeof(cmdalias_t*), CompareAliases);

	// Process '+' aliases and their corresponding '-' aliases
	for (i = 0; i < plus_count; i++) {
		cmdalias_t* plus_alias = plus_aliases[i];
		qboolean found_partner = false;

		for (j = 0; j < minus_count; j++) {
			cmdalias_t* minus_alias = minus_aliases[j];

			if (q_strcasecmp(plus_alias->name + 1, minus_alias->name + 1) == 0) {
				// Remove trailing newlines from copies
				char plus_value[MAX_ALIAS_VALUE];
				char minus_value[MAX_ALIAS_VALUE];

				Q_strncpy(plus_value, plus_alias->value, MAX_ALIAS_VALUE);
				RemoveTrailingNewline(plus_value);

				Q_strncpy(minus_value, minus_alias->value, MAX_ALIAS_VALUE);
				RemoveTrailingNewline(minus_value);

				Alias_WriteOne(f, plus_alias->name, plus_value);
				Alias_WriteOne(f, minus_alias->name, minus_value);

				found_partner = true;
				break;
			}
		}

		if (!found_partner) {
			// Print unpaired '+' alias
			char plus_value[MAX_ALIAS_VALUE];
			Q_strncpy(plus_value, plus_alias->value, MAX_ALIAS_VALUE);
			RemoveTrailingNewline(plus_value);

			Alias_WriteOne(f, plus_alias->name, plus_value);
		}
	}

	// Print unpaired '-' aliases
	for (i = 0; i < minus_count; i++) {
		cmdalias_t* minus_alias = minus_aliases[i];
		qboolean found_partner = false;

		for (j = 0; j < plus_count; j++) {
			cmdalias_t* plus_alias = plus_aliases[j];

			if (q_strcasecmp(minus_alias->name + 1, plus_alias->name + 1) == 0) {
				found_partner = true;
				break;
			}
		}

		if (!found_partner) {
			// Print unpaired '-' alias
			char minus_value[MAX_ALIAS_VALUE];
			Q_strncpy(minus_value, minus_alias->value, MAX_ALIAS_VALUE);
			RemoveTrailingNewline(minus_value);

			Alias_WriteOne(f, minus_alias->name, minus_value);
		}
	}

	// Print other aliases
	for (i = 0; i < other_count; i++) {
		alias = other_aliases[i];
		char value_copy[MAX_ALIAS_VALUE];
		Q_strncpy(value_copy, alias->value, MAX_ALIAS_VALUE);
		RemoveTrailingNewline(value_copy);

		Alias_WriteOne(f, alias->name, value_copy);
	}
}

/*
=============================================================================

					COMMAND EXECUTION

=============================================================================
*/

#define	MAX_ARGS		80

static	int			cmd_argc;
static	char		*cmd_argv[MAX_ARGS];
static	char		cmd_null_string[] = "";
static	const char	*cmd_args = NULL;
static	const char	*cmd_rawargs = NULL;

cmd_source_t	cmd_source;

//johnfitz -- better tab completion
//static	cmd_function_t	*cmd_functions;		// possible commands to execute
cmd_function_t	*cmd_functions;		// possible commands to execute
//johnfitz

/*
===============
Load_Ghost_ID_f // woods #smartafk load that backup name if AFK in name at startup, and clear it
===============
*/
void Load_Ghost_ID_f (void)
{
	char buffer[5];

	FILE* f;

	f = fopen(va("%s/id1/backups/ghost.txt", com_basedir), "r");

	if (f == NULL) // lets not load backup
	{
		//Con_Printf("no AFK backup to restore from"); //no file means it was deleted normally
		return;
	}

	while (fgets(buffer, sizeof(buffer), f) != NULL)
	{
		Con_Printf("your last ghostcode was ^m%.3s\n", buffer);
	}

	fclose(f);
}

/*
============
Cmd_IsReservedName -- woods #iwtabcomplete

Returns true if name starts with 2 underscores
============
*/
qboolean Cmd_IsReservedName (const char* name)
{
	return name[0] == '_' && name[1] == '_';
}

/*
============
Cmd_List_f -- johnfitz
============
*/
typedef struct
{
	cmd_function_t		*cmd;
	const cvarhist_t	*hist;
} cmdlist_row_t;

static int Cmd_ListRowCompareDesc (const void *pa, const void *pb)
{
	const cmdlist_row_t *a = (const cmdlist_row_t *)pa;
	const cmdlist_row_t *b = (const cmdlist_row_t *)pb;
	return CvarHist_CompareDateDesc (a->hist, a->cmd->name, b->hist, b->cmd->name);
}

static qboolean Cmd_ParsePositiveInt (const char *s, int *out)
{
	const char *p;
	int val = 0;

	if (!s || !*s)
		return false;
	for (p = s; *p; p++)
	{
		if (*p < '0' || *p > '9')
			return false;
		if (val > 100000)
			return false;
		val = val * 10 + (*p - '0');
	}
	if (val <= 0)
		return false;
	*out = val;
	return true;
}

void Cmd_List_f (void)
{
	cmd_function_t	*cmd;
	const char	*partial = NULL;
	const char	*engine_filter = NULL;
	const char	*date_filter = NULL;
	const char	*since_version = NULL;
	int		i, len = 0, count = 0, shown = 0, limit = 0;
	qboolean	wildcard = false, sort_latest = false, show_history = false;

	for (i = 1; i < Cmd_Argc(); i++)
	{
		const char *arg = Cmd_Argv(i);
		const char *c;

		if (*arg == '-' && arg[1])
		{
			/* Keep "-forward", "-back", etc. usable as command prefixes if not a flag. */
			qboolean is_option = true;
			for (c = arg + 1; *c; c++)
			{
				if (*c != 'l' && *c != 'n' && *c != 'e' && *c != 'h')
				{
					is_option = false;
					break;
				}
			}
			if (is_option)
			{
				for (c = arg + 1; *c; c++)
				{
					switch (*c)
					{
					case 'l': sort_latest = show_history = true; break;
					case 'n':
						if (++i >= Cmd_Argc() || !Cmd_ParsePositiveInt (Cmd_Argv(i), &limit))
						{
							Con_SafePrintf ("cmdlist: -n requires a positive number\n");
							return;
						}
						break;
					case 'e':
						if (++i >= Cmd_Argc() || !CvarHist_IsValidEngineFilter (Cmd_Argv(i)))
						{
							Con_SafePrintf ("cmdlist: -e requires an engine (qssm, qss, qs, fitz, quake)\n");
							return;
						}
						engine_filter = Cmd_Argv(i);
						show_history = true;
						break;
					case 'h':
						Con_SafePrintf ("cmdlist [-l] [-n count] [-e engine] [year|version] [prefix or wildcard]\n"
							"  -l: sort by date added (newest first)\n"
							"  -n count: show at most count commands\n"
							"  -e engine: filter by engine (qssm, qss, qs, fitz, quake)\n"
							"  year|version: filter by year (2026) or added since release (1.7.0)\n");
						return;
					}
				}
				continue;
			}
		}

		if (!since_version && CvarHist_IsVersionToken (arg))
		{
			since_version = (arg[0] == 'v' || arg[0] == 'V') ? (arg + 1) : arg;
			sort_latest = show_history = true;
		}
		else if (!date_filter && CvarHist_IsYearToken (arg))
		{
			date_filter = arg;
			sort_latest = show_history = true;
		}
		else if (!partial && *arg)
		{
			partial = arg;
			len = Q_strlen(partial);
			wildcard = strchr(partial, '*') || strchr(partial, '?');
		}
	}

	if (show_history && !CvarHist_Available ())
	{
		Con_SafePrintf ("cmdlist: history is unavailable (misc/history.json missing from qssm.pak)\n");
		return;
	}

	if (sort_latest)
	{
		int total_cmds = 0;
		cmdlist_row_t *rows;

		for (cmd = cmd_functions; cmd; cmd = cmd->next)
			total_cmds++;
		rows = total_cmds ? (cmdlist_row_t *)malloc ((size_t)total_cmds * sizeof (*rows)) : NULL;
		if (total_cmds && !rows)
		{
			Con_SafePrintf ("cmdlist: out of memory\n");
			return;
		}

		for (cmd = cmd_functions; cmd; cmd = cmd->next)
		{
			const cvarhist_t *hist;

			if (cmd->srctype == src_server)
				continue;
			if (Cmd_IsReservedName(cmd->name))
				continue;
			if (partial && (wildcard ? !wildcmp(partial, cmd->name) : Q_strncmp(partial, cmd->name, len)))
				continue;

			hist = CvarHist_Find (cmd->name, CVARHIST_CMD);
			if (engine_filter && (!hist || !CvarHist_MatchEngine (hist->engine, engine_filter)))
				continue;
			if (date_filter && !CvarHist_MatchDate (hist, date_filter))
				continue;
			if (since_version && !CvarHist_AddedSinceVersion (hist, since_version))
				continue;

			rows[count].cmd = cmd;
			rows[count].hist = hist;
			count++;
		}

		if (count > 1)
			qsort (rows, (size_t)count, sizeof (*rows), Cmd_ListRowCompareDesc);

		if (count > 0)
		{
			Con_SafePrintf ("%-15s  %-10s  %s\n", "First seen", "Engine", "Command");
			Con_SafePrintf ("-------------------------------------------------------\n");
		}
		for (i = 0; i < count; i++)
		{
			if (limit > 0 && shown >= limit)
				break;
			Con_SafePrintf ("%-15s  %-10s  %s\n",
				CvarHist_DateDisplay (rows[i].hist),
				CvarHist_EngineShort (rows[i].hist ? rows[i].hist->engine : NULL),
				rows[i].cmd->name);
			shown++;
		}
		free (rows);
	}
	else
	{
		for (cmd = cmd_functions; cmd; cmd = cmd->next)
		{
			const cvarhist_t *hist = NULL;

			if (cmd->srctype == src_server)
				continue;
			if (Cmd_IsReservedName(cmd->name))
				continue;
			if (partial && (wildcard ? !wildcmp(partial, cmd->name) : Q_strncmp(partial, cmd->name, len)))
				continue;

			if (show_history)
			{
				hist = CvarHist_Find (cmd->name, CVARHIST_CMD);
				if (engine_filter && (!hist || !CvarHist_MatchEngine (hist->engine, engine_filter)))
					continue;
				if (date_filter && !CvarHist_MatchDate (hist, date_filter))
					continue;
				if (since_version && !CvarHist_AddedSinceVersion (hist, since_version))
					continue;
			}

			count++;
			if (limit > 0 && shown >= limit)
				continue;

			if (show_history)
			{
				if (shown == 0)
				{
					Con_SafePrintf ("%-15s  %-10s  %s\n", "First seen", "Engine", "Command");
					Con_SafePrintf ("-------------------------------------------------------\n");
				}
				Con_SafePrintf ("%-15s  %-10s  %s\n",
					CvarHist_DateDisplay (hist),
					CvarHist_EngineShort (hist ? hist->engine : NULL),
					cmd->name);
			}
			else
			{
				Con_SafePrintf ("   %s\n", cmd->name);
			}
			shown++;
		}
	}

	if (limit > 0 && shown < count)
		Con_SafePrintf ("showing %i of %i commands", shown, count);
	else
		Con_SafePrintf ("%i commands", count);
	if (since_version)
		Con_SafePrintf (" since %s", since_version);
	if (date_filter)
		Con_SafePrintf (" from %s", date_filter);
	if (engine_filter)
		Con_SafePrintf (" (%s)", engine_filter);
	if (partial)
		Con_SafePrintf (wildcard ? " matching \"%s\"" : " beginning with \"%s\"", partial);
	Con_SafePrintf ("\n");
}

/*
============
Cmd_ListAllContaining

scans through each command and cvar names+descriptions for the given substring
descriptions come from the bundled misc/descriptions.json (descriptions.c) and are only searched by an explicit apropos/find.
============
*/
// woods -- maxshow==0 means print everything (an explicit "apropos").
// The unknown-command suggestion list is reached from the command buffer, which
// is also where a server's stufftext ends up once it fails the src_server pass,
// so a one-character unknown command can make a client print hundreds of lines
// to the console, system console and logfile.  (Printing goes through
// Con_SafePrintf, so it does not force screen updates.)  Show enough to be
// useful, summarise the rest, and keep the total count honest.
#define CMD_MAX_SUGGESTIONS	20

static int Cmd_ListAllContaining(const char* substr, int maxshow)
{
	char tmpbuf[256];
	int hits = 0;
	int shown = 0;
	cmd_function_t* cmd;
	cvar_t* var;
	cmdalias_t* alias;
	const char* plural;
	const char* plural2; // woods #addaliases


	for (cmd = cmd_functions; cmd; cmd = cmd->next)
	{
		if (cmd->srctype != src_server && q_strcasestr(cmd->name, substr) && !Cmd_IsReservedName(cmd->name))
		{
			hits++;
			if (!maxshow || shown++ < maxshow)
				Con_SafePrintf("   %s\n", COM_TintSubstring(cmd->name, substr, tmpbuf, sizeof(tmpbuf)));
		}
	}

	for (var = Cvar_FindVarAfter("", 0) ; var; var=var->next)
	{
		if (q_strcasestr(var->name, substr))
		{
			hits++;
			if (!maxshow || shown++ < maxshow)
				Con_SafePrintf ("   %s (current value: \"%s\")\n", COM_TintSubstring(var->name, substr, tmpbuf, sizeof(tmpbuf)), var->string);
		}
	}

	for (alias = cmd_alias; alias; alias = alias->next)
	{
		if (!Cmd_IsReservedName(alias->name) && q_strcasestr(alias->name, substr))
		{
			hits++;
			if (!maxshow || shown++ < maxshow)
				Con_SafePrintf("   %s (alias)\n", COM_TintSubstring(alias->name, substr, tmpbuf, sizeof(tmpbuf)));
		}
	}

	// woods -- an explicit search also matches description text, so "find
	// gamma" reaches settings that only mention gamma. Names already listed
	// above and entries this build doesn't register are skipped.
	if (!maxshow)
	{
		int i, deschits = 0;
		const char *name, *shortdesc, *longdesc;

		for (i = 0; Desc_Get(i, &name, &shortdesc, &longdesc); i++)
		{
			if (q_strcasestr(name, substr) || (!q_strcasestr(shortdesc, substr) && !q_strcasestr(longdesc, substr)))
				continue;
			if (!Cvar_FindVar(name) && !(Cmd_Exists(name) && !Cmd_IsReservedName(name)))
				continue;
			if (!deschits++)
				Con_SafePrintf("descriptions mentioning '%s':\n", substr);
			Con_SafePrintf("   %s - %s\n", name, shortdesc);
		}
		hits += deschits;
	}

	if (maxshow && hits > maxshow)
		Con_SafePrintf ("   ...and %d more\n", hits - maxshow);

	plural = (hits == 1) ? "" : "s";
	plural2 = (hits == 1) ? "" : "es"; // woods #addaliases
	if (!hits)
	{
		if (!maxshow)
			Con_SafePrintf("no cvars/commands/aliases contain '%s'\n", substr);
	}
	else
		Con_SafePrintf("%d cvar%s/command%s/alias%s containing '%s'\n", hits, plural, plural, plural2, substr); // woods #addaliases
	return hits;
}

// Case-insensitive edit distance, including adjacent swapped letters.  Three
// fixed rows avoid allocating a matrix for every registered name.  Reject long
// tokens and stop once no prefix can be within the small typo budget.
static int Cmd_NameDistance (const char *input, const char *name, int limit)
{
	int rows[3][MAXCMDLINE];
	size_t n = strlen(input), m = strlen(name);
	size_t i, j;

	if (n >= MAXCMDLINE || m >= MAXCMDLINE ||
		n > m + limit || m > n + limit)
		return limit + 1;
	// Never confuse a press command with a release command.
	if ((input[0] == '+' || input[0] == '-' || name[0] == '+' || name[0] == '-') &&
		input[0] != name[0])
		return limit + 1;

	for (j = 0; j <= m; j++)
		rows[0][j] = j;
	for (i = 1; i <= n; i++)
	{
		int *row = rows[i % 3];
		int *prev = rows[(i - 1) % 3];
		int best = row[0] = i;
		for (j = 1; j <= m; j++)
		{
			int cost = q_tolower(input[i - 1]) != q_tolower(name[j - 1]);
			row[j] = q_min(q_min(row[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
			if (i > 1 && j > 1 &&
				q_tolower(input[i - 1]) == q_tolower(name[j - 2]) &&
				q_tolower(input[i - 2]) == q_tolower(name[j - 1]))
				row[j] = q_min(row[j], rows[(i - 2) % 3][j - 2] + 1);
			best = q_min(best, row[j]);
		}
		if (best > limit)
			return limit + 1;
	}
	return rows[n % 3][m];
}

#define CMD_MAX_TYPO_SUGGESTIONS 5
typedef struct
{
	const char *names[CMD_MAX_TYPO_SUGGESTIONS];
	int count;
	int distance;
	qboolean has_prefix;
	qboolean more;
} cmd_suggestions_t;

static void Cmd_ConsiderSuggestion (cmd_suggestions_t *suggestions, const char *input, const char *name)
{
	int i, j;
	int distance, limit;
	size_t n = strlen(input), m = strlen(name), shorter = q_min(n, m);

	if (Cmd_IsReservedName(name))
		return;
	if (!q_strncasecmp(name, input, n))
		suggestions->has_prefix = true;
	// Two-character typos can find names like "map", without matching every
	// one- or two-letter shortcut. Scale the budget with both names' lengths.
	if (n == 2 && m < 3)
		return;
	limit = q_min(suggestions->distance, shorter < 6 ? 1 : shorter < 9 ? 2 : 3);
	distance = Cmd_NameDistance(input, name, limit);
	if (distance > limit)
		return;
	if (distance < suggestions->distance)
	{
		suggestions->count = 0;
		suggestions->distance = distance;
		suggestions->more = false;
	}
	// Keep only the closest names, sorted and deduplicated across registries.
	for (i = 0; i < suggestions->count; i++)
	{
		int order = q_strcasecmp(name, suggestions->names[i]);
		if (!order)
			return;
		if (order < 0)
			break;
	}
	if (suggestions->count == CMD_MAX_TYPO_SUGGESTIONS)
		suggestions->more = true;
	if (i == CMD_MAX_TYPO_SUGGESTIONS)
		return;
	if (suggestions->count < CMD_MAX_TYPO_SUGGESTIONS)
		suggestions->count++;
	for (j = suggestions->count - 1; j > i; j--)
		suggestions->names[j] = suggestions->names[j - 1];
	suggestions->names[i] = name;
}

static qboolean Cmd_SuggestName (const char *input)
{
	cmd_suggestions_t suggestions = {0};
	char tinted[MAXCMDLINE];
	cmd_function_t *cmd;
	cvar_t *var;
	cmdalias_t *alias;
	size_t len = strlen(input);
	int i;

	if (len < 2 || len >= MAXCMDLINE)
		return false;
	suggestions.distance = len < 6 ? 1 : len < 9 ? 2 : 3;
	for (cmd = cmd_functions; cmd; cmd = cmd->next)
		if (cmd->srctype != src_server)
			Cmd_ConsiderSuggestion(&suggestions, input, cmd->name);
	for (var = Cvar_FindVarAfter("", 0); var; var = var->next)
		Cmd_ConsiderSuggestion(&suggestions, input, var->name);
	for (alias = cmd_alias; alias; alias = alias->next)
		Cmd_ConsiderSuggestion(&suggestions, input, alias->name);
	// Preserve intentional prefixes ("con", "vid_", etc.). Otherwise a close
	// typo should beat an incidental substring: "connectt" -> "connect",
	// rather than listing only "net_connecttimeout".
	if (suggestions.has_prefix || !suggestions.count)
		return false;
	Con_SafePrintf("Unknown command \"%s\"\n", input);
	// Use the native alternate font palette, as partial-name searches do.
	if (suggestions.count == 1)
		Con_SafePrintf("Did you mean %s?\n", COM_TintString(suggestions.names[0], tinted, sizeof(tinted)));
	else if (suggestions.count > 1)
	{
		Con_SafePrintf("Did you mean one of these?\n");
		for (i = 0; i < suggestions.count; i++)
			Con_SafePrintf("   %s\n", COM_TintString(suggestions.names[i], tinted, sizeof(tinted)));
		if (suggestions.more)
			Con_SafePrintf("   ...more equally close matches\n");
	}
	return true;
}

/*
============
Cmd_Apropos_f
============
*/
void Cmd_Apropos_f(void)
{
	const char* substr = Cmd_Argv(1);
	if (!*substr)
	{
		Con_SafePrintf("%s <substring> : search through commands, cvars and aliases for the given substring\n", Cmd_Argv(0));
		return;
	}
	Cmd_ListAllContaining(substr, 0);	// explicit request -- no cap
}

/*
====================
Cmd_PrintTxt_f -- Prints a text file into the console -- woods from joequake #printtxt
====================
*/
void Cmd_PrintTxt_f(void)
{
	char	name[MAX_FILELENGTH], buf[256] = { 0 };
	FILE* f;

	if (cmd_source != src_command)
		return;

	if (Cmd_Argc() != 2)
	{
		Con_Printf("\nprinttxt <txtfile> : prints a text file located in quake folder\n\nexample: printtxt id1/config.cfg or printtxt history.txt\n\n");
		return;
	}

	Q_strncpy(name, Cmd_Argv(1), sizeof(name));
	Q_strncpy(buf, va("%s/%s", com_basedir, name), sizeof(buf));

	if (!(f = fopen(buf, "rt")))
	{
		Con_Printf("ERROR: couldn't open %s\n", name);
		return;
	}

	Con_Printf("\n");
	while (fgets(buf, 256, f))
	{
		Con_Printf("%s", buf);
		memset(buf, 0, sizeof(buf));
	}

	Con_Printf("\n");
	fclose(f);
}

/*
====================
Cmd_History_f -- woods #history
====================
*/
static void Cmd_PrintConsoleHistory (void)
{
	if (!History_IsSaving())
	{
		Con_Printf("console history is disabled (con_savehistory 0)\n");
		return;
	}

	History_Shutdown();
	History_Init();
	Cmd_ExecuteString("printtxt history.txt\n", src_command);
}

static void Cmd_PrintServerHistory (void)
{
	filelist_item_t *item;
	int count = 0;

	ServerList_Init();

	Con_Printf("\n");
	for (item = serverlist; item; item = item->next)
	{
		Con_Printf("%-24s  %s\n", item->name,
			item->data[0] ? item->data : "date unavailable (migrated)");
		count++;
	}
	Con_Printf("%d server%s found\n\n", count, count == 1 ? "" : "s");
}

void Cmd_History_f(void)
{
	const char* secondary = NULL;

	if (Cmd_Argc() >= 2)
	{
		secondary = Cmd_Argv(1);
	
		if (!strcmp(secondary, "servers") || !strcmp(secondary, "-s") || !strcmp(secondary, "s"))
		{ 
			Cmd_PrintServerHistory();
			return;
		}
	
		if (!strcmp(secondary, "console") || !strcmp(secondary, "-c") || !strcmp(secondary, "c"))
		{
			Cmd_PrintConsoleHistory();
			return;
		}

		if (!strcmp(secondary, "all") || !strcmp(secondary, "-a") || !strcmp(secondary, "a"))
		{
			Con_Printf("\n^mserver history:\n");
			Cmd_PrintServerHistory();
			Con_Printf("^mconsole history:\n");
			Cmd_PrintConsoleHistory();
			return;
		}
	}

	Con_Printf("\n");
	Con_Printf("usage: history <option>\n");
	Con_Printf("options:\n\n");
	Con_Printf("all, -a, a      show all history\n");
	Con_Printf("console, -c, c  console history\n");
	Con_Printf("servers, -s, s  server connection history\n");
	Con_Printf("\nrelated controls:\n");
	Con_Printf("clearhistory    clear console history\n");
	Con_Printf("con_savehistory save console history (0/1)\n");
	
	Con_Printf("\n");

}

/*
============
Alias_List_f -- woods #aliaslist
============
*/
void Alias_List_f(void)
{
	cmdalias_t* alias;
	const char* partial;
	int		len, count;

	if (Cmd_Argc() > 1)
	{
		partial = Cmd_Argv(1);
		len = Q_strlen(partial);
	}
	else
	{
		partial = NULL;
		len = 0;
	}

	count = 0;
	for (alias = cmd_alias; alias; alias = alias->next)
	{
		if (partial && Q_strncmp(partial, alias->name, len))
		{
			continue;
		}
		Con_SafePrintf("   %s\n", alias->name);
		count++;
	}


	Con_SafePrintf("%i aliases", count);
	if (partial)
	{
		Con_SafePrintf(" beginning with \"%s\"", partial);
	}
	Con_SafePrintf("\n");
}

/*
============
Cmd_If_f -- woods #if

if <condition> [then] <command> [else <command>]

A condition is one or more clauses joined by "and"/"&&" and "or"/"||"
("and" binds tighter). Each clause is <cvar> [<op> <value>]; in place of
a cvar, serverinfo:<key> and userinfo:<key> read the server's info string
and our own userinfo. Keys are case-sensitive; a missing key reads as
empty text, not an error.
Values that both parse as numbers compare numerically; anything else
compares as case-insensitive text, so "if name == bob" works. "isin" is
true when the cvar's text appears inside the value ("if skill isin
"2 3""). Without an operator, a numeric cvar is true when non-zero
and any other cvar is true when it is not empty.

The chosen branch runs right after the if, like an alias. A branch that
is one quoted argument is unquoted, so "echo a; echo b" runs both
commands; several arguments keep their original text and quoting.

Operators, then/else, isin and and/or follow ezQuake's Cmd_If_Old and
Cmd_If_New (ezquake-source e5f2f6ae62); no expression parser or regex.
============
*/
typedef enum
{
	IF_NONZERO, IF_EQUAL, IF_NOT_EQUAL, IF_LESS, IF_GREATER, IF_LESS_EQUAL, IF_GREATER_EQUAL,
	IF_ISIN, IF_NOT_ISIN
} if_op_t;

static const struct { const char *name; if_op_t op; } if_ops[] =
{
	{ "==",    IF_EQUAL },
	{ "=",     IF_EQUAL },
	{ "!=",    IF_NOT_EQUAL },
	{ "<>",    IF_NOT_EQUAL },
	{ "<",     IF_LESS },
	{ ">",     IF_GREATER },
	{ "<=",    IF_LESS_EQUAL },
	{ ">=",    IF_GREATER_EQUAL },
	{ "isin",  IF_ISIN },		// woods (ezquake) #if
	{ "!isin", IF_NOT_ISIN },
};

#define IF_MAX_TOKENS	(MAX_ARGS + 64)

// The argument text after the command name, split the way
// Cmd_TokenizeString splits it, with each token's raw extent kept so
// branches can be copied with their quoting intact.
typedef struct
{
	int			count;
	const char	*starts[IF_MAX_TOKENS];
	const char	*ends[IF_MAX_TOKENS];
	char		words[IF_MAX_TOKENS][8];	// unquoted short tokens, for keywords and operators
} if_tokens_t;

static void Cmd_If_Usage (void)
{
	Con_Printf ("\nusage: if <cvar> [<op> <value>] [and|or ...] [then] <command> [else <command>]\n\n");
	Con_Printf ("operators: == != < > <= >= isin !isin (also = and <>)\n");
	Con_Printf ("numbers compare as numbers, anything else as text (case ignored)\n");
	Con_Printf ("isin: the cvar's text appears inside the value\n");
	Con_Printf ("with no operator, runs when the cvar is non-zero (or non-empty text)\n");
	Con_Printf ("serverinfo:<key> and userinfo:<key> test info keys (missing = empty)\n");
	Con_Printf ("join conditions with and/&& and or/|| (and binds tighter)\n");
	Con_Printf ("quote a branch to run several commands: \"echo a; echo b\"\n\n");
	Con_Printf ("examples:\n");
	Con_Printf ("  if r_drawviewmodel echo viewmodel on\n");
	Con_Printf ("  if fov >= 110 \"fov 90; echo narrow\" else \"fov 110; echo wide\"\n");
	Con_Printf ("  if skill isin \"2 3\" and coop echo hard coop\n");
	Con_Printf ("  if serverinfo:mode == ctf exec ctf.cfg else exec dm.cfg\n\n");
	Con_Printf ("see also: if_exists\n\n");
}

static qboolean Cmd_If_Tokenize (if_tokens_t *t)
{
	const char *data, *start;

	t->count = 0;
	data = Cmd_Args ();
	for (;;)
	{
		while (*data && (unsigned char)*data <= ' ' && *data != '\n')
			data++;
		if (!*data || *data == '\n')
			return true;
		if (t->count == IF_MAX_TOKENS)
		{
			Con_Printf ("%s: too many arguments\n", Cmd_Argv(0));
			return false;
		}
		start = data;
		data = COM_Parse (data);
		if (!data)
			return true;
		t->starts[t->count] = start;
		t->ends[t->count] = data;
		// a quoted token is never a keyword or operator
		if (*start == '"' || strlen (com_token) >= sizeof(t->words[0]))
			t->words[t->count][0] = 0;
		else
			q_strlcpy (t->words[t->count], com_token, sizeof(t->words[0]));
		t->count++;
	}
}

// Token i's text with quotes removed. Tokens past MAX_ARGS never reach
// here: conditions sit at the front of the line.
static const char *Cmd_If_Word (int i)
{
	return Cmd_Argv (i + 1);
}

// Copies the raw text of tokens [first, last) into dst. A lone quoted token
// is copied unquoted so its ';' separators reach the command buffer.
static qboolean Cmd_If_Branch (char *dst, size_t dstsize, const if_tokens_t *t, int first, int last)
{
	const char *from, *to;
	size_t len;

	if (first >= last)
		return false;

	from = t->starts[first];
	to = t->ends[last - 1];
	if (last - first == 1 && *from == '"')
	{
		from++;
		if (to > from && to[-1] == '"')
			to--;
	}

	len = to - from;
	if (len >= dstsize)
	{
		Con_Printf ("%s: command too long\n", Cmd_Argv(0));
		return false;
	}
	memcpy (dst, from, len);
	dst[len] = 0;
	return true;
}

// Splits tokens [first, count) at an optional leading "then" and the first
// "else", checks both branches are present, and runs the chosen one.
static void Cmd_If_Run (const if_tokens_t *t, int first, qboolean result)
{
	char	command[MAXCMDLINE];
	int		i, else_at = -1, then_end;

	if (first < t->count && !q_strcasecmp (t->words[first], "then"))
		first++;

	for (i = first; i < t->count; i++)
	{
		if (!q_strcasecmp (t->words[i], "else"))
		{
			else_at = i;
			break;
		}
	}
	then_end = else_at >= 0 ? else_at : t->count;

	if (first >= then_end)
	{
		Con_Printf ("%s: missing command\n", Cmd_Argv(0));
		return;
	}
	if (else_at >= 0 && else_at + 1 >= t->count)
	{
		Con_Printf ("%s: missing command after \"else\"\n", Cmd_Argv(0));
		return;
	}

	if (result)
	{
		if (!Cmd_If_Branch (command, sizeof(command), t, first, then_end))
			return;
	}
	else
	{
		if (else_at < 0)
			return;
		if (!Cmd_If_Branch (command, sizeof(command), t, else_at + 1, t->count))
			return;
	}

	// run next, before anything already queued (same as alias expansion)
	Cbuf_InsertText (command);
}

static qboolean Cmd_If_ParseNumber (const char *s, double *out)
{
	char *end;

	while (*s == ' ' || *s == '\t')
		s++;
	if (!*s)
		return false;
	*out = strtod (s, &end);
	if (end == s)
		return false;
	while (*end == ' ' || *end == '\t')
		end++;
	return *end == 0;
}

static qboolean Cmd_If_Compare (const char *lhs, if_op_t op, const char *rhs)
{
	double	a, b;
	int		cmp;

	switch (op)
	{
	case IF_NONZERO:
		if (Cmd_If_ParseNumber (lhs, &a))
			return a != 0;
		return *lhs != 0;
	case IF_ISIN:
		return *lhs && q_strcasestr (rhs, lhs) != NULL;
	case IF_NOT_ISIN:
		return !(*lhs && q_strcasestr (rhs, lhs) != NULL);
	default:
		break;
	}

	if (Cmd_If_ParseNumber (lhs, &a) && Cmd_If_ParseNumber (rhs, &b))
		cmp = (a > b) - (a < b);
	else
	{
		cmp = q_strcasecmp (lhs, rhs);
		cmp = (cmp > 0) - (cmp < 0);
	}

	switch (op)
	{
	case IF_EQUAL:			return cmp == 0;
	case IF_NOT_EQUAL:		return cmp != 0;
	case IF_LESS:			return cmp < 0;
	case IF_GREATER:		return cmp > 0;
	case IF_LESS_EQUAL:		return cmp <= 0;
	case IF_GREATER_EQUAL:	return cmp >= 0;
	default:				return false;
	}
}

static qboolean Cmd_If_IsAnd (const char *w)
{
	return !q_strcasecmp (w, "and") || !strcmp (w, "&&");
}

static qboolean Cmd_If_IsOr (const char *w)
{
	return !q_strcasecmp (w, "or") || !strcmp (w, "||");
}

// Resolves a clause's left side: a cvar, or serverinfo:<key> / userinfo:<key>.
// Returns NULL (after printing why) when the clause can't be evaluated.
static const char *Cmd_If_Lookup (const char *name, char *buf, size_t bufsize)
{
	cvar_t *cvar;

	if (!q_strncasecmp (name, "serverinfo:", 11))
	{
		// stale after a disconnect until the next connection clears cl
		if (cls.state != ca_connected || !name[11])
			return "";
		return Info_GetKey (cl.serverinfo, name + 11, buf, bufsize);
	}
	if (!q_strncasecmp (name, "userinfo:", 9))
	{
		// all of it is sent to the server anyway, so no secret check
		if (!name[9])
			return "";
		return Info_GetKey (cls.userinfo, name + 9, buf, bufsize);
	}

	cvar = Cvar_FindVar (name);
	if (!cvar)
	{
		Con_Printf ("if: cvar \"%s\" not found\n", name);
		return NULL;
	}
	// woods #remotecmd -- comparisons are an oracle: a server could probe a
	// numeric password one guess (or one bisection step) at a time.
	if ((cvar->flags & CVAR_SECRET) && Cmd_IsUntrusted ())
	{
		Con_Printf ("if: %s is not available to server commands\n", cvar->name);
		return NULL;
	}
	return cvar->string;
}

void Cmd_If_f (void)
{
	if_tokens_t	t;
	char		infobuf[1024];
	const char	*lhs, *rhs;
	if_op_t		op;
	int			pos, i;
	qboolean	any_group = false, group = true, clause;

	if (Cmd_Argc() < 3)
	{
		Cmd_If_Usage ();
		return;
	}
	if (!Cmd_If_Tokenize (&t))
		return;

	// result = (c1 and c2 ...) or (c3 ...) or ...
	pos = 0;
	for (;;)
	{
		if (pos >= t.count || pos + 1 >= Cmd_Argc())
		{
			Con_Printf ("if: missing cvar\n");
			return;
		}

		lhs = Cmd_If_Lookup (Cmd_If_Word (pos), infobuf, sizeof(infobuf));
		if (!lhs)
			return;
		pos++;

		op = IF_NONZERO;
		rhs = "";
		for (i = 0; pos < t.count && i < (int)countof(if_ops); i++)
		{
			if (!strcmp (t.words[pos], if_ops[i].name))
			{
				if (pos + 1 >= t.count)
				{
					Con_Printf ("if: missing value after \"%s\"\n", if_ops[i].name);
					return;
				}
				op = if_ops[i].op;
				rhs = Cmd_If_Word (pos + 1);
				pos += 2;
				break;
			}
		}

		clause = Cmd_If_Compare (lhs, op, rhs);
		group = group && clause;

		if (pos < t.count && Cmd_If_IsAnd (t.words[pos]))
		{
			pos++;
			continue;
		}
		any_group = any_group || group;
		if (pos < t.count && Cmd_If_IsOr (t.words[pos]))
		{
			group = true;
			pos++;
			continue;
		}
		break;
	}

	Cmd_If_Run (&t, pos, any_group);
}

/*
============
Cmd_IfExists_f -- woods (ezquake) #if

if_exists <cvar|alias|command> <name> [then] <command> [else <command>]

From ezQuake's Cmd_If_Exists_f (ezquake-source 48da2f223f), with the
same then/else branches as if instead of two positional commands.
============
*/
void Cmd_IfExists_f (void)
{
	if_tokens_t	t;
	const char	*type, *name;
	qboolean	result;

	if (Cmd_Argc() < 4)
	{
		Con_Printf ("\nusage: if_exists <cvar|alias|command> <name> [then] <command> [else <command>]\n\n");
		Con_Printf ("examples:\n");
		Con_Printf ("  if_exists cvar r_grass \"r_grass 1\"\n");
		Con_Printf ("  if_exists alias +zoom echo found +zoom else echo no +zoom alias\n\n");
		return;
	}
	if (!Cmd_If_Tokenize (&t))
		return;

	type = Cmd_Argv (1);
	name = Cmd_Argv (2);
	if (!q_strcasecmp (type, "cvar"))
		result = Cvar_FindVar (name) != NULL;
	else if (!q_strcasecmp (type, "alias"))
		result = Cmd_AliasExists (name);
	else if (!q_strcasecmp (type, "command") || !q_strcasecmp (type, "cmd"))
		result = Cmd_Exists (name);
	else
	{
		Con_Printf ("if_exists: type must be cvar, alias or command\n");
		return;
	}

	Cmd_If_Run (&t, 2, result);
}

/*
============
Random_f -- woods #randomcmd
============
*/
void Random_f (void)
{
	const int CMD_NAME_ARG = 1;
	int numArgs = Cmd_Argc();
	int selectedNum;
	int i;
	char sayCommand[MAXCMDLINE];
	char argsString[MAXCMDLINE] = "";
	const char *randomizePrefix = "say randomize: ";
	const char *resultPrefix = "say result: ";
	const size_t argsStringSize = sizeof(sayCommand) - strlen(randomizePrefix) - strlen("\n");

	if (numArgs <= CMD_NAME_ARG + 1) // Command name + at least one option
	{
		Con_Printf ("\nusage: random <option1> <option2> ... <optionN>\n\n");
		return;
	}

	// select a random argument number
	selectedNum = CMD_NAME_ARG + (rand() % (numArgs - CMD_NAME_ARG));
	const char* selectedArg = Cmd_Argv (selectedNum);

	// construct a string with all the arguments
	for (i = CMD_NAME_ARG; i < numArgs; i++)
	{
		const char* arg = Cmd_Argv(i);

		if (q_strlcat(argsString, arg, argsStringSize) >= argsStringSize)
		{
			Con_Printf ("\nToo many arguments for random command.\n\n");
			return;
		}

		if (i < numArgs - 1)
		{
			if (q_strlcat(argsString, ", ", argsStringSize) >= argsStringSize)
			{
				Con_Printf ("\ntoo many arguments for random command.\n\n");
				return;
			}
		}
	}

	if (cls.state == ca_connected)
	{
		q_strlcpy (sayCommand, randomizePrefix, sizeof(sayCommand));
		q_strlcat (sayCommand, argsString, sizeof(sayCommand));
		q_strlcat (sayCommand, "\n", sizeof(sayCommand));
		Cbuf_AddText (sayCommand);

		q_strlcpy (sayCommand, resultPrefix, sizeof(sayCommand));
		q_strlcat (sayCommand, selectedArg, sizeof(sayCommand));
		q_strlcat (sayCommand, "\n", sizeof(sayCommand));
		Cbuf_AddText (sayCommand);
	}
	else
		Con_Printf ("result: ^m%s\n", selectedArg);
}

/*
============
Cmd_Init
============
*/
void Cmd_Init (void)
{
	Cmd_AddCommand ("cmdlist", Cmd_List_f); //johnfitz
	Cmd_AddCommand ("lastid", Load_Ghost_ID_f); // woods for ghostcode memory #ghostcode
	Cmd_AddCommand ("unalias", Cmd_Unalias_f); //johnfitz
	Cmd_AddCommand ("unaliasall", Cmd_Unaliasall_f); //johnfitz

	Cmd_AddCommand ("stuffcmds",Cmd_StuffCmds_f);
	Cmd_AddCommand ("exec",Cmd_Exec_f);
	Cmd_AddCommand ("cfg_convert", CFG_Convert_f); // woods #cfgconvert
	Cmd_AddCommand ("echo",Cmd_Echo_f);
	Cmd_AddCommand ("alias",Cmd_Alias_f);
	Cmd_AddCommand ("aliasedit", Alias_Edit_f); // woods #aliaslist
	Cmd_AddCommand ("cmd", Cmd_ForwardToServer);
	Cmd_AddCommand ("wait", Cmd_Wait_f);

	Cmd_AddCommand ("apropos", Cmd_Apropos_f);
	Cmd_AddCommand ("find", Cmd_Apropos_f);

	Cmd_AddCommand("__cfgmarker", Cmd_CfgMarker_f); // woods - Skip apropos text for unknown commands executed from config (ironwail)
	Cmd_AddCommand("printtxt", Cmd_PrintTxt_f);
	Cmd_AddCommand("aliaslist", Alias_List_f); // woods #aliaslist
	Cmd_AddCommand("history", Cmd_History_f); // woods #history
	Cmd_AddCommand ("if", Cmd_If_f); // woods #if
	Cmd_AddCommand ("if_exists", Cmd_IfExists_f); // woods #if
	Cmd_AddCommand ("random", Random_f); // woods #randomcmd

	Cvar_RegisterVariable (&cl_nopext);
	Cvar_RegisterVariable (&cmd_warncmd);
	Cvar_RegisterVariable (&cl_aliasoverlap);
}

/*
============
Cmd_Argc
============
*/
int	Cmd_Argc (void)
{
	return cmd_argc;
}

/*
============
Cmd_Argv
============
*/
const char	*Cmd_Argv (int arg)
{
	if (arg < 0 || arg >= cmd_argc)
		return cmd_null_string;
	return cmd_argv[arg];
}

/*
============
Cmd_Args
============
*/
const char	*Cmd_Args (void)
{
	if (!cmd_args)
		return "";
	return cmd_args;
}

/*
============
Cmd_RawArgs

Returns the original argument text after ordinary command-separating spaces
and tabs, before COM_Parse discards low Quake character bytes as whitespace.
============
*/
const char *Cmd_RawArgs (void)
{
	if (!cmd_rawargs)
		return "";
	return cmd_rawargs;
}

/*
============
Cmd_AddArg  -- woods #iwtabcomplete
============
*/
void Cmd_AddArg (const char* arg)
{
	if (cmd_argc < MAX_ARGS)
	{
		cmd_argv[cmd_argc] = Z_Strdup(arg);
		cmd_argc++;
	}
}

/*
============
Cmd_TokenizeString

Parses the given string into command line tokens.
============
*/
void Cmd_TokenizeString (const char *text)
{
	int		i;

// clear the args from the last string
	for (i=0 ; i<cmd_argc ; i++)
		Z_Free (cmd_argv[i]);

	cmd_argc = 0;
	cmd_args = NULL;
	cmd_rawargs = NULL;

	while (1)
	{
		if (cmd_argc == 1 && !cmd_rawargs)
		{
			cmd_rawargs = text;
			while (*cmd_rawargs == ' ' || *cmd_rawargs == '\t')
				cmd_rawargs++;
		}

// skip whitespace up to a /n
		while (*text && (unsigned char)*text <= ' ' && *text != '\n')
		{
			text++;
		}

		if (*text == '\n')
		{	// a newline seperates commands in the buffer
			text++;
			break;
		}

		if (!*text)
			return;

		if (cmd_argc == 1)
			 cmd_args = text;

		text = COM_Parse (text);
		if (!text)
			return;

		if (cmd_argc < MAX_ARGS)
		{
			cmd_argv[cmd_argc] = Z_Strdup (com_token);
			cmd_argc++;
		}
	}

}

/*
============
Cmd_AddCommand

spike -- added an extra arg for client (also renamed and made a macro)
============
*/
cmd_function_t *Cmd_AddCommand2 (const char *cmd_name, xcommand_t function, cmd_source_t srctype, qboolean qcinterceptable)
{
	cmd_function_t	*cmd;
	cmd_function_t	*cursor,*prev; //johnfitz -- sorted list insert

// fail if the command is a variable name
	if (Cvar_VariableString(cmd_name)[0])
	{
		Con_Printf ("Cmd_AddCommand: %s already defined as a var\n", cmd_name);
		return NULL;
	}
	// woods #remotecmd -- commands are matched before cvars, so a CSQC
	// registercommand("rcon_password") made while the cvar is still empty
	// would receive the user's typed password through CSQC_ConsoleCommand
	{
		cvar_t *var = Cvar_FindVar (cmd_name);
		if (var && (var->flags & (CVAR_SECRET|CVAR_PROTECTED)))
		{
			Con_Printf ("Cmd_AddCommand: %s is a protected var\n", cmd_name);
			return NULL;
		}
	}

// fail if the command already exists
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
	{
		if (!Q_strcmp (cmd_name, cmd->name) && cmd->srctype == srctype)
		{
			if (cmd->function != function && function)
				Con_Printf ("Cmd_AddCommand: %s already defined\n", cmd_name);
			return NULL;
		}
	}

	if (host_initialized)
	{
		cmd = (cmd_function_t *) malloc(sizeof(*cmd) + strlen(cmd_name)+1);
		if (!cmd)
			Sys_Error ("Cmd_AddCommand2: out of memory (%s)", cmd_name);
		cmd->name = strcpy((char*)(cmd + 1), cmd_name);
		cmd->dynamic = true;
	}
	else
	{
		cmd = (cmd_function_t *) Hunk_Alloc (sizeof(*cmd));
		cmd->name = cmd_name;
		cmd->dynamic = false;
	}
	cmd->function = function;
	cmd->completion = NULL;
	cmd->srctype = srctype;
	cmd->qcinterceptable = qcinterceptable;

	//johnfitz -- insert each entry in alphabetical order
	if (cmd_functions == NULL || strcmp(cmd->name, cmd_functions->name) < 0) //insert at front
	{
		cmd->next = cmd_functions;
		cmd_functions = cmd;
	}
	else //insert later
	{
		prev = cmd_functions;
		cursor = cmd_functions->next;
		while ((cursor != NULL) && (strcmp(cmd->name, cursor->name) > 0))
		{
			prev = cursor;
			cursor = cursor->next;
		}
		cmd->next = prev->next;
		prev->next = cmd;
	}
	//johnfitz

	if (cmd->dynamic)
		return cmd;
	return NULL;
}
void Cmd_RemoveCommand (cmd_function_t *cmd)
{
	cmd_function_t **link;
	for (link = &cmd_functions; *link; link = &(*link)->next)
	{
		if (*link == cmd)
		{
			*link = cmd->next;
			free(cmd);
			return;
		}
	}
	Sys_Error ("Cmd_RemoveCommand unable to remove command %s",cmd->name);
}

/*
============
Cmd_Find -- woods #iwtabcomplete
============
*/
cmd_function_t* Cmd_FindCommand (const char* cmd_name)
{
	cmd_function_t* cmd;

	for (cmd = cmd_functions; cmd; cmd = cmd->next)
	{
		if (!q_strcasecmp (cmd_name, cmd->name))
		{
			if (cmd->srctype != src_command)	// these commands only exist in certain situations... so pretend they don't exist here.
				continue;
			return cmd;
		}
	}

	return NULL;
}

/*
============
Cmd_Exists -- woods #iwtabcomplete
============
*/
qboolean Cmd_Exists (const char* cmd_name)
{
	return Cmd_FindCommand (cmd_name) != NULL;
}

qboolean Cmd_ExistsForConsole (const char *cmd_name)
{
	cmd_function_t *cmd;

	for (cmd = cmd_functions; cmd; cmd = cmd->next)
		if (cmd->srctype != src_server && !q_strcasecmp (cmd_name, cmd->name))
			return true;
	return false;
}

/*
============
Cmd_Exists2 -- woods #ezsay
============
*/
qboolean	Cmd_Exists2(const char* cmd_name)
{
	cmd_function_t* cmd;

	for (cmd = cmd_functions; cmd; cmd = cmd->next)
	{
		if (!Q_strcmp(cmd_name, cmd->name))
		{
			//if (cmd->srctype != src_command)	//these commands only exist in certain situations... so pretend they don't exist here.
			//	continue;
			return true;
		}
	}

	return false;
}

qboolean Cmd_IsQuitMistype (const char* input) // woods -- #smartquit
{
	if (!input)
		return false;

	if (Cvar_FindVar(input) || Cmd_Exists2(input) || Cmd_AliasExists(input))
		return false;

	if (q_strncasecmp(input, "qu", 2) != 0) 
		return false; // Not a mistype for "quit"

	const char* correct_cmd = "quit"; // Define the correct command

	int threshold = 2; 	// Define a threshold for mistypes (e.g., distance <= 2)
	int distance = LevenshteinDistance(input, correct_cmd); // Calculate the Levenshtein distance

	if (distance == -1)
		return false;

	return distance > 0 && distance <= threshold; 	// Return true if within the threshold, else false
}

/*
============
Cmd_ExecuteString

A complete command line has been parsed, so try to execute it
FIXME: lookupnoadd the token to speed search?
============
*/
qboolean	Cmd_ExecuteString (const char *text, cmd_source_t src)
{
	cmd_function_t	*cmd;
	cmdalias_t		*a;

	cmd_source = src;
	Cmd_TokenizeString (text);

// execute the command line
	if (!Cmd_Argc())
		return true;		// no tokens

	// woods -- #smartquit -- the mistyped-"quit" prompt used to live here, but
	// Cmd_ExecuteString cannot tell a human apart from a config, an alias body
	// or a server stufftext: aliases are re-inserted into the buffer and
	// unrecognised stufftext is re-queued, so both arrive as src_command.  A
	// server could raise an untimed modal on a client, and on a dedicated
	// server SCR_ModalMessage auto-answers "yes" so any "qu" typo shut it down.
	// The prompt now happens where the provenance is known: Key_Console, at the
	// point a line is submitted from the interactive console.

// check functions
	for (cmd=cmd_functions ; cmd ; cmd=cmd->next)
	{
		if (!q_strcasecmp (cmd_argv[0],cmd->name))
		{
			if (src == src_client && cmd->srctype != src_client)
				continue;
			else if (src == src_command && cmd->srctype == src_server)
				continue;	//src_command can execute anything but server commands (which it ignores, allowing for alternative behaviour)
			else if (src == src_server && cmd->srctype != src_server)
				continue;	//src_server may only execute server commands (such commands must be safe to parse within the context of a network message, so no disconnect/connect/playdemo/etc)
			else
			{
				qboolean ret = false;
				qcvm_t *oldvm;
				if (!ret && cmd->function && (!cmd->qcinterceptable || src == src_client))
				{
					cmd->function ();
					ret = true;
				}
				oldvm = ret?NULL:qcvm;
				if (oldvm)
					PR_SwitchQCVM(NULL);
				if (!ret && cl.qcvm.extfuncs.CSQC_ConsoleCommand)
				{
					PR_SwitchQCVM(&cl.qcvm);
					PR_CSQC_SyncGlobals();
					G_INT(OFS_PARM0) = PR_MakeTempString(text);
					PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_ConsoleCommand);
					ret = G_FLOAT(OFS_RETURN);
					PR_SwitchQCVM(NULL);
				}
				if (!ret && cls.menu_qcvm.extfuncs.m_consolecommand)
				{
					PR_SwitchQCVM(&cls.menu_qcvm);
					G_INT(OFS_PARM0) = PR_MakeTempString(text);
					PR_ExecuteProgram(cls.menu_qcvm.extfuncs.m_consolecommand);
					ret = G_FLOAT(OFS_RETURN);
					PR_SwitchQCVM(NULL);
				}
				if (oldvm)
					PR_SwitchQCVM(oldvm);
				if (!ret && cmd->function)
				{
					cmd->function ();
					ret = true;
				}
				if (!ret)
					Con_Printf ("gamecode not running, cannot \"%s\"\n", Cmd_Argv(0));
			}
			return true;
		}
	}

	if (src == src_client)
	{	//spike -- please don't execute similarly named aliases, nor custom cvars...
		Con_DPrintf("%s tried to %s\n", host_client->name, text);
		return false;
	}
	if (src != src_command)
		return false;

// check alias
	for (a=cmd_alias ; a ; a=a->next)
	{
		if (!q_strcasecmp (cmd_argv[0], a->name))
		{
			// woods #remotecmd -- a server-defined alias stays untrusted even when a local bind runs it
			Cbuf_InsertTextOrigin (a->value, a->untrusted || Cmd_IsUntrusted ());
			return true;
		}
	}

// check cvars
	if (!Cvar_Command ())
		if (cmd_warncmd.value || developer.value)
		{
			if (in_cfg_exec) // woods - Skip apropos text for unknown commands executed from config (ironwail)
				Con_Printf("Unknown command \"%s\"\n", Cmd_Argv(0));
			else if (!Cmd_SuggestName(Cmd_Argv(0)) &&
				!Cmd_ListAllContaining(Cmd_Argv(0), CMD_MAX_SUGGESTIONS))
				Con_SafePrintf("Unknown command \"%s\"\n", Cmd_Argv(0));
		}

	return true;
}

static char *Cmd_AppendChatChar (char *dst, char *end, int c)
{
	if (dst < end)
		*dst++ = (char)c;
	return dst;
}

static char *Cmd_AppendChatString (char *dst, char *end, const char *s)
{
	if (!s)
		return dst;
	while (*s && dst < end)
		*dst++ = *s++;
	return dst;
}

static char *Cmd_AppendChatFmt (char *dst, char *end, const char *fmt, ...) FUNC_PRINTF(3,4);
static char *Cmd_AppendChatFmt (char *dst, char *end, const char *fmt, ...)
{
	va_list args;
	int len;
	size_t remaining;

	if (dst >= end)
		return end;

	remaining = (size_t)(end - dst);
	va_start(args, fmt);
	len = q_vsnprintf(dst, remaining + 1, fmt, args);
	va_end(args);

	if (len < 0 || (size_t)len > remaining)
		return end;
	return dst + len;
}

/*
===================
Cmd_ForwardToServer

Sends the entire command line over to the server
===================
*/
void Cmd_ForwardToServer (void)
{
	char *dst, *end, buff[512];		// JPG - used for say/say_team formatting // woods #pqteam
	const char* src; // woods add const
	int minutes, seconds, match_time;	// JPG - used for %t // woods #pqteam
	
	if (cls.state != ca_connected)
	{
		Con_Printf ("Can't \"%s\", not connected\n", Cmd_Argv(0));
		return;
	}

	if (cls.demoplayback)
		return;		// not really connected

	if (cl.modtype == 1)
	{
		for (int i = 0; i < Cmd_Argc() - 1; i++) // woods - hack pending transition to *observer
		{
			if (!q_strcasecmp(Cmd_Argv(i), "setinfo") &&
				!q_strcasecmp(Cmd_Argv(i + 1), "observer"))
			{
				Con_Printf("\nchanging ^mobserver^m key is not allowed\n\n");
				return;
			}
		}
	}

	// Refuse a command that cannot fit instead of letting SZ_GetSpace Host_Error the connection:
	// a server can stufftext one, and binds, aliases and configs are not held to the 256-character
	// console line.  Checked before anything is written, so a refusal leaves no dangling opcode.
	// Budget by path: say formats into buff (expanding % macros, possibly as say_team), the cmd
	// protocols/pext replies are short fixed strings, everything else is name + args.
	{
		qboolean saypath = (!q_strcasecmp(Cmd_Argv(0), "say") || !q_strcasecmp(Cmd_Argv(0), "say_team")) && Cmd_Argc() > 1;
		size_t argslen = Cmd_Argc() > 1 ? strlen(Cmd_Args()) : 1;
		size_t needed = 1 + strlen(Cmd_Argv(0)) + 1 + 16 + (saypath ? sizeof(buff) : q_max(argslen, (size_t)64));

		if (cls.message.cursize < 0 || (size_t)cls.message.cursize + needed > (size_t)cls.message.maxsize)
		{
			Con_Printf ("\"%s\" is too long to send to the server\n", Cmd_Argv(0));
			return;
		}
	}

	MSG_WriteByte (&cls.message, clc_stringcmd);

	//----------------------------------------------------------------------
// JPG - handle say separately for formatting--start // woods #pqteam
	if ((!q_strcasecmp(Cmd_Argv(0), "say") || !q_strcasecmp(Cmd_Argv(0), "say_team")) && Cmd_Argc() > 1)
	{
		if (ctrlpressed && !q_strcasecmp(Cmd_Argv(0), "say")) // woods #saymodifier
			SZ_Print(&cls.message, "say_team");
		else if (ctrlpressed && !q_strcasecmp(Cmd_Argv(0), "say_team")) // woods #saymodifier
			SZ_Print(&cls.message, "say");
		else
			SZ_Print(&cls.message, Cmd_Argv(0));
		SZ_Print(&cls.message, " ");

		src = Cmd_Args();
		dst = buff;
		end = buff + sizeof(buff) - 1;
		while (*src && dst < end)
		{
			if (*src == '%')
			{
				switch (*++src)
				{
				case 'h':
					dst = Cmd_AppendChatFmt(dst, end, "%d", cl.stats[STAT_HEALTH]);
					break;

				case 'a':
				{
					char* ch = "[G]:[Y]:[R]";
					int first = 1;
					int item;

					dst = Cmd_AppendChatFmt(dst, end, "%d", cl.stats[STAT_ARMOR]);
					//R00k: added to show armor type					
					if (cl.stats[STAT_ARMOR] > 0)
					{
						for (item = rogue ? RIT_ARMOR1 : IT_ARMOR1; item <= (rogue ? RIT_ARMOR3 : IT_ARMOR3); item *= 2)
						{
							if (*ch != ':' && (cl.items & item))
							{
								if (!first)
									dst = Cmd_AppendChatChar(dst, end, ',');
								first = 0;
								while (*ch && *ch != ':')
									dst = Cmd_AppendChatChar(dst, end, *ch++);
							}
							for (; *ch && *ch != ':'; ch++)
								;
							if (!*ch)
								break;
							ch++;
						}
					}
				}
				break;

				case 'A':
					if (cl.stats[STAT_HEALTH] > 0)
					{
						switch (cl.stats[STAT_ACTIVEWEAPON])
						{
						case IT_SHOTGUN:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "shells");
							}
							else
							{
								if (cl.stats[STAT_SHELLS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need shells ");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d shells", cl.stats[STAT_SHELLS]);
							}
							break;

						case IT_SUPER_SHOTGUN:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "shells");
							}
							else
							{
								if (cl.stats[STAT_SHELLS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need shells ");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d shells", cl.stats[STAT_SHELLS]);
							}
							break;

						case IT_NAILGUN:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "nails");
							}
							else
							{
								if (cl.stats[STAT_NAILS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need nails ");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d nails", cl.stats[STAT_NAILS]);
							}
							break;

						case IT_SUPER_NAILGUN:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "nails");
							}
							else
							{
								if (cl.stats[STAT_NAILS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need nails ");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d nails", cl.stats[STAT_NAILS]);
							}
							break;

						case IT_GRENADE_LAUNCHER:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "rockets");
							}
							else
							{
								if (cl.stats[STAT_ROCKETS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need rockets");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d rockets", cl.stats[STAT_ROCKETS]);
							}
							break;

						case IT_ROCKET_LAUNCHER:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "rockets");
							}
							else
							{
								if (cl.stats[STAT_ROCKETS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need rockets");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d rockets", cl.stats[STAT_ROCKETS]);
							}
							break;

						case IT_LIGHTNING:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "cells");
							}
							else
							{
								if (cl.stats[STAT_CELLS] < 5)
									dst = Cmd_AppendChatString(dst, end, "I need cells");
								else
									dst = Cmd_AppendChatFmt(dst, end, "%d cells", cl.stats[STAT_CELLS]);
							}
							break;

						default:
							if (*++src == 't')
							{
								dst = Cmd_AppendChatString(dst, end, "nothing ");
							}
							break;
						}
					}
					else
						dst = Cmd_AppendChatString(dst, end, "I need RL");
					break;

				case 'r':
					if (cl.stats[STAT_HEALTH] > 0 && (cl.items & IT_ROCKET_LAUNCHER))
					{
						if (cl.stats[STAT_ROCKETS] < 5)
							dst = Cmd_AppendChatString(dst, end, "I need rockets");
						else
							dst = Cmd_AppendChatString(dst, end, "I have RL");
					}
					else
						dst = Cmd_AppendChatString(dst, end, "I need RL");
					break;

				case 'l':
					// guard cl.entities[cl.viewentity] like CL_Viewpos_f: ca_connected can
					// coexist with a NULL/short cl.entities during signon
					if (cl.entities && cl.viewentity >= 1 && cl.viewentity < cl.num_entities)
						dst = Cmd_AppendChatString(dst, end, LOC_GetLocation(cl.entities[cl.viewentity].origin));
					break;

				case 'd':
					dst = Cmd_AppendChatString(dst, end, LOC_GetLocation(cl.death_location));
					break;
				case 'D':
					if (cl.stats[STAT_HEALTH] <= 0)
						dst = Cmd_AppendChatString(dst, end, "died");
					break;

				case 'c':
					dst = Cmd_AppendChatFmt(dst, end, "%d", cl.stats[STAT_CELLS]);
					break;

				case 'x':
					dst = Cmd_AppendChatFmt(dst, end, "%d", cl.stats[STAT_ROCKETS]);
					break;

				case 'R':
					if (cl.items & IT_SIGIL1)
					{
						dst = Cmd_AppendChatString(dst, end, "Resistance");
						break;
					}
					if (cl.items & IT_SIGIL2)
					{
						dst = Cmd_AppendChatString(dst, end, "Strength");
						break;
					}
					if (cl.items & IT_SIGIL3)
					{
						dst = Cmd_AppendChatString(dst, end, "Haste");
						break;
					}
					if (cl.items & IT_SIGIL4)
					{
						dst = Cmd_AppendChatString(dst, end, "Regen");
						break;
					}
					break;

				case 'F':
					if (cl.items & IT_KEY1)
					{
						dst = Cmd_AppendChatString(dst, end, "Blue Flag");
						break;
					}
					if (cl.items & IT_KEY2)
					{
						dst = Cmd_AppendChatString(dst, end, "Red Flag");
						break;
					}
					break;

				case 'p':
					if (cl.stats[STAT_HEALTH] > 0)
					{
						if (cl.items & IT_QUAD)
						{
							dst = Cmd_AppendChatString(dst, end, "our quad");  // woods added our
							if (cl.items & (IT_INVULNERABILITY | IT_INVISIBILITY))
								dst = Cmd_AppendChatChar(dst, end, '+');
						}
						if (cl.items & IT_INVULNERABILITY)
						{
							dst = Cmd_AppendChatString(dst, end, "our pent"); // woods added our
							if (cl.items & IT_INVISIBILITY)
								dst = Cmd_AppendChatChar(dst, end, '+');
						}
						if (cl.items & IT_INVISIBILITY)
							dst = Cmd_AppendChatString(dst, end, "our ring"); // woods added our

						//						if (cl.items & IT_SUIT)
							//						dst = Cmd_AppendChatString(dst, end, "biosuit");//R00k lol "team Biosuit"
					}
					break;

				case 'w':	// JPG 3.00
				{
					int first = 1;
					int item;
					char* ch = "SSG:NG:SNG:GL:RL:LG";
					if (cl.stats[STAT_HEALTH] > 0)
					{
						for (item = IT_SUPER_SHOTGUN; item <= IT_LIGHTNING; item *= 2)
						{
							if (*ch != ':' && (cl.items & item))
							{
								if (!first)
									dst = Cmd_AppendChatChar(dst, end, ',');
								first = 0;
								while (*ch && *ch != ':')
									dst = Cmd_AppendChatChar(dst, end, *ch++);
							}
							for (; *ch && *ch != ':'; ch++)
								;
							if (!*ch)
								break;
							ch++;
						}
					}
					if (first)
						dst = Cmd_AppendChatString(dst, end, "no weapons");
				}
				break;

				case 'z':	// woods added for only reporting rl and lg
				{
					int first = 1;
					int item;
					char* ch = "with RL:LG";  // woods only care about lg and rl
					if (cl.stats[STAT_HEALTH] > 0)
					{
						for (item = IT_ROCKET_LAUNCHER; item <= IT_LIGHTNING; item *= 2) // woods only care about lg and rl
						{
							if (*ch != ':' && (cl.items & item))
							{
								if (!first)
									dst = Cmd_AppendChatChar(dst, end, ' ');  // woods changed divider
								first = 0;
								while (*ch && *ch != ':')
									dst = Cmd_AppendChatChar(dst, end, *ch++);
							}
							for (; *ch && *ch != ':'; ch++)
								;
							if (!*ch)
								break;
							ch++;
						}
					}
				//	if (first)
						//	dst = Cmd_AppendChatString(dst, end, "nothing");  // woods changed to one word, easier to read
				}
				break;
				//R00k added W for weapon in hand based on pq_weapons.string
				case 'W':
					if (cl.stats[STAT_HEALTH] > 0)
					{
						int		item;
						char* ch = "SSG:NG:SNG:GL:RL:LG";

						for (item = IT_SUPER_SHOTGUN; item <= IT_LIGHTNING; item *= 2)
						{
							if (*ch != ':' && (item == cl.stats[STAT_ACTIVEWEAPON]))
							{
								while (*ch && *ch != ':')
									dst = Cmd_AppendChatChar(dst, end, *ch++);
								break;
							}
							for (; *ch && *ch != ':'; ch++)
								;
							if (!*ch)
								break;
							ch++;
						}
					}
					else
						dst = Cmd_AppendChatString(dst, end, "no weapons");
					break;

				case '%':
					dst = Cmd_AppendChatChar(dst, end, '%');
					break;

				case 't':
					if ((cl.minutes || cl.seconds) && cl.seconds < 128)
					{
						if (cl.match_pause_time)
							match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.match_pause_time - cl.last_match_time));
						else
							match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
						minutes = match_time / 60;
						seconds = match_time - 60 * minutes;
					}
					else
					{
						minutes = cl.time / 60;
						seconds = cl.time - 60 * minutes;
						minutes &= 511;
					}
					dst = Cmd_AppendChatFmt(dst, end, "%d:%02d", minutes, seconds);
					break;

				case 'T':
					if ((cl.minutes || cl.seconds) && cl.seconds < 128)
					{
						if (cl.match_pause_time)
							match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.match_pause_time - cl.last_match_time));
						else
							match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
						minutes = match_time / 60;
						seconds = match_time - 60 * minutes;
					}
					else
					{
						minutes = cl.time / 60;
						seconds = cl.time - 60 * minutes;
						minutes &= 511;
					}
					dst = Cmd_AppendChatFmt(dst, end, ":%02d", seconds);
					break;

				default:
					dst = Cmd_AppendChatChar(dst, end, '%');
					if (*src)
						dst = Cmd_AppendChatChar(dst, end, *src);
					break;
				}
				if (*src)
					src++;
			}
			else
				dst = Cmd_AppendChatChar(dst, end, *src++);
		}
		*dst = 0;
		Chat_HistoryStore(buff);

		if (!strcmp(Cmd_Argv(1), "f_version")) // woods make f_version print for legacy clients
		{
			SZ_Print(&cls.message, "q_version\n");
			MSG_WriteByte(&cls.message, clc_stringcmd);
			SZ_Print(&cls.message, Cmd_Argv(0));
			SZ_Print(&cls.message, " ");
			SZ_Print(&cls.message, "f_version\n");
			return;
		}

		if (!strcmp(Cmd_Argv(1), "f_system")) // woods make f_system print for legacy clients
		{
			SZ_Print(&cls.message, "q_sysinfo\n");
			MSG_WriteByte(&cls.message, clc_stringcmd);
			SZ_Print(&cls.message, Cmd_Argv(0));
			SZ_Print(&cls.message, " ");
			SZ_Print(&cls.message, "f_system\n");
			return;
		}

		SZ_Print(&cls.message, buff);
		return;
	}
	// JPG - handle say separately for formatting--end
	//----------------------------------------------------------------------

	if (q_strcasecmp(Cmd_Argv(0), "cmd") != 0)
	{
		SZ_Print (&cls.message, Cmd_Argv(0));
		SZ_Print (&cls.message, " ");
	}
	else
	{
		//hack zone for compat.
		//stuffcmd("cmd foo\n") is a good way to query the client to see if it knows foo because the server is guarenteed a response even if it doesn't understand it, saving a timeout
		if (!strcmp(Cmd_Args(), "protocols"))
		{	//server asked us for a list of protocol numbers that we claim to support. this allows cool servers like fte to autodetect higher limits etc.
			//servers may assume that the client's preferred protocol will be listed first.
			SZ_Print (&cls.message, va("protocols %i %i %i %i %i", PROTOCOL_RMQ, PROTOCOL_FITZQUAKE, PROTOCOL_VERSION_BJP3, PROTOCOL_VERSION_DP7, PROTOCOL_NETQUAKE));
			return;
		}
		if (!strcmp(Cmd_Args(), "pext") && !cl_nopext.value)
		{	//server asked us for a key+value list of the extensions+attributes we support
			SZ_Print (&cls.message, va("pext"
						" %#x %#x"
						" %#x %#x",
						PROTOCOL_FTE_PEXT1, PEXT1_SUPPORTED_CLIENT,
						PROTOCOL_FTE_PEXT2, PEXT2_SUPPORTED_CLIENT));
			return;
		}
	}
	if (Cmd_Argc() > 1)
		SZ_Print (&cls.message, Cmd_Args());
	else
		SZ_Print (&cls.message, "\n");
}
