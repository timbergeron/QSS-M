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

#ifndef __CONSOLE_H
#define __CONSOLE_H

//
// console
//
extern int con_totallines;
extern int con_backscroll;
extern int con_x;	//for testing if there's trailing junk that needs an \n
extern	qboolean con_forcedup;	// because no entities to refresh
extern qboolean con_initialized;
extern byte *con_chars;
extern	int	con_notifylines_; // woods from proquake 493 #notifylines
extern char con_lastcenterstring[]; //johnfitz

void Con_DrawCharacter (int cx, int line, int num);

void Con_CheckResize (void);
void Con_Init (void);
void Con_DrawConsole (int lines, qboolean drawinput);
int Con_PageLines (void);
void Con_Printf (const char *fmt, ...) FUNC_PRINTF(1,2);
void Con_DWarning (const char *fmt, ...) FUNC_PRINTF(1,2); //ericw
void Con_Warning (const char *fmt, ...) FUNC_PRINTF(1,2); //johnfitz
void Con_DPrintf (const char *fmt, ...) FUNC_PRINTF(1,2);
void Con_DPrintf2 (const char *fmt, ...) FUNC_PRINTF(1,2); //johnfitz
void Con_LinkPrintf (const char *addr, const char *fmt, ...) FUNC_PRINTF(2,3);
void Con_SafePrintf (const char *fmt, ...) FUNC_PRINTF(1,2);
/* Capture Printf, SafePrintf and DPrintf on the calling thread. The text is temporary. */
typedef void (*con_thread_print_fn)(void *context, const char *text, qboolean developer_only);
void Con_SetThreadPrintCapture (con_thread_print_fn capture, void *context);
/* Prints from other threads wait here for the main thread. */
void Con_InitThreadPrints (void);
void Con_FlushThreadPrints (void);
void Con_DrawNotify (void);
void Con_ClearNotify (void);
void Con_ToggleConsole_f (void);
qboolean Con_IsRedirected(void);	//returns true if its redirected. this generally means that things are a little more verbose.
void Con_Redirect(void(*flush)(const char *text));
#define CON_REDIRECT_BUFFER_SIZE 8192

typedef enum { // woods #iwtabcomplete
	TABCOMPLETE_AUTOHINT,
	TABCOMPLETE_USER,
} tabcomplete_t;

typedef enum {
	QW_MAPLIST_UNLOADED,
	QW_MAPLIST_LOADED,
	QW_MAPLIST_FAILED
} qw_maplist_state_t;

void Con_Show (void);
void Con_Hide (void);

const char *Con_Quakebar (int len);
void Con_TabComplete (tabcomplete_t mode); // woods #iwtabcomplete
void Con_DedicatedTabComplete(char* text, size_t buf_size, int* textlen, int* cursor_pos);
qboolean Con_TabCompleteBuffer(char *text, size_t buf_size, int *cursor_pos,
	char *partial_state, size_t partial_size, qboolean reverse, qboolean quiet);
void Con_TabHintBuffer(const char *text, char *hint, size_t hint_size);
void Con_DedicatedResetTabState(void);
void Con_AddToTabList (const char* name, const char* partial, const char* type, const char* param); // woods #iwtabcomplete -- add arg #demolistsort
void Con_AddToTabListMatched (const char* name, const char* partial, const char* type, const char* param, const char* match_name); // woods -- match against alt name, insert original
void Con_SetTabHintDisplayOnly (void);
void Con_AddModelNamesToTabList (const char *partial, qboolean list_completion); // woods #iwtabcomplete -- cl.model_name[] helper
void Con_ModelName_List_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete
void Con_SoundPath_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete -- paths under sound/
void Con_MapsSubdir_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete -- folders under maps/
void Con_SkyName_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete
void Con_MapName_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete
void Con_ServerHistory_Completion_f (cvar_t *cvar, const char *partial); // woods #iwtabcomplete
const char *Con_DequakePartial (const char *partial, char *dst, size_t dstsize); // woods -- dequake helper for name tab completion
void Con_AddNameToTabList (const char *name, const char *partial, const char *match_partial); // woods -- add a player/history name to the tab list
qboolean Con_Match (const char* str, const char* partial); // woods #iwtabcomplete
qboolean Con_TokenIsCommandPrefix (const char *token); // woods #chatcomplete
void Con_LogCenterPrint (const char *str);
void Con_UpdateCenterPrint (void);	// woods #centerlog -- main-thread flush of a deferred centerprint

qboolean QWMapList_LoadOnce (void);
void QWMapList_Reload (void);
qw_maplist_state_t QWMapList_State (void);
qboolean QWMapList_IsRefreshing (void);
const char *QWMapList_StateName (void);
const char *QWMapList_NameAt (int index);
int QWMapList_Count (void);
unsigned int QWMapList_Generation (void);
#define QW_MAPTITLE_SIZE 128
void QWMapTitles_LoadOnce (void);
void QWMapTitles_Invalidate (void);
const char *QWMapTitles_TitleForName (const char *name);
int QWMapList_CompletionCap (void);

// woods #conselection
void Con_ForceMouseMove (void);
void Con_Scroll (int lines);
void Con_ScrollToLine (int line);
void Con_SelectAll (void);
void Con_MoveSelection (int dir_x, int dir_y);
qboolean Con_CopySelectionToClipboard (void);
qboolean Con_ChatMouseButton (qboolean down);
qboolean Con_CopyHotLink (void); // woods #conurl -- right-click copies the hovered link
void Con_ReloadIBeamCursor (void); // woods #customcursor - reload console cursors
void Con_ForgetCursor (void *cursor); // woods #conselection - clear cached pointer before destroying an SDL cursor

//
// debuglog
//
void LOG_Init (quakeparms_t *parms);
void LOG_Close (void);
void Con_DebugLog (const char *msg);

#endif	/* __CONSOLE_H */
