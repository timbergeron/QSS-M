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

#ifndef _Q_COMMON_H
#define _Q_COMMON_H

// comndef.h  -- general definitions

#if defined(_WIN32)
#ifdef _MSC_VER
#  pragma warning(disable:4244)
	/* 'argument'	: conversion from 'type1' to 'type2',
			  possible loss of data */
#  pragma warning(disable:4305)
	/* 'identifier'	: truncation from 'type1' to 'type2' */
	/*  in our case, truncation from 'double' to 'float' */
#  pragma warning(disable:4267)
	/* 'var'	: conversion from 'size_t' to 'type',
			  possible loss of data (/Wp64 warning) */
#endif	/* _MSC_VER */
#endif	/* _WIN32 */

#undef	min
#undef	max

#if (defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L))
#define GENERIC_TYPES(x, separator) \
	x(int, i) separator \
	x(unsigned int, u) separator \
	x(long, l) separator \
	x(unsigned long, ul) separator \
	x(long long, ll) separator \
	x(unsigned long long, ull) separator \
	x(float, f) separator \
	x(double, d)

#define COMMA ,
#define NO_COMMA

#define IMPL_GENERIC_FUNCS(type, suffix) \
static inline type q_min_##suffix (type a, type b) { \
	return (a < b) ? a : b; \
} \
static inline type q_max_##suffix (type a, type b) { \
	return (a > b) ? a : b; \
} \
static inline type clamp_##suffix (type minval, type val, type maxval) { \
	return (val < minval) ? minval : ((val > maxval) ? maxval : val); \
}

GENERIC_TYPES (IMPL_GENERIC_FUNCS, NO_COMMA)

#define SELECT_Q_MIN(type, suffix) type: q_min_##suffix
#define q_min(a, b) _Generic((a) + (b), GENERIC_TYPES (SELECT_Q_MIN, COMMA))(a, b)

#define SELECT_Q_MAX(type, suffix) type: q_max_##suffix
#define q_max(a, b) _Generic((a) + (b), GENERIC_TYPES (SELECT_Q_MAX, COMMA))(a, b)

#define SELECT_CLAMP(type, suffix) type: clamp_##suffix
#define CLAMP(minval, val, maxval) _Generic((minval) + (val) + (maxval), \
	GENERIC_TYPES (SELECT_CLAMP, COMMA))(minval, val, maxval)

#elif defined(__GNUC__)
/* min and max macros with type checking -- based on tyrquake. */
#define q_max(a,b) ({           \
    const __typeof(a) a_ = (a); \
    const __typeof(b) b_ = (b); \
    (void)(&a_ == &b_);         \
    (a_ > b_) ? a_ : b_;        \
})
#define q_min(a,b) ({           \
    const __typeof(a) a_ = (a); \
    const __typeof(b) b_ = (b); \
    (void)(&a_ == &b_);         \
    (a_ < b_) ? a_ : b_;        \
})
#define CLAMP(_minval, x, _maxval) ({           \
    const __typeof(x) x_ = (x);                 \
    const __typeof(_minval) valmin_ = (_minval);\
    const __typeof(_maxval) valmax_ = (_maxval);\
    (void)(&x_ == &valmin_);                    \
    (void)(&x_ == &valmax_);                    \
    (x_ < valmin_) ? valmin_ :                  \
    (x_ > valmax_) ? valmax_ : x_;              \
})

#else
#define	q_min(a, b)	(((a) < (b)) ? (a) : (b))
#define	q_max(a, b)	(((a) > (b)) ? (a) : (b))
#define	CLAMP(_minval, x, _maxval)		\
	((x) < (_minval) ? (_minval) :		\
	 (x) > (_maxval) ? (_maxval) : (x))
#endif

#define LERP(a, b, t) ((a) + ((b)-(a))*(t)) // woods #zoom (ironwail)

#define countof(x) (sizeof(x)/sizeof((x)[0]))

typedef struct sizebuf_s
{
	qboolean	allowoverflow;	// if false, do a Sys_Error
	qboolean	overflowed;		// set to true if the buffer size failed
	byte		*data;
	int		maxsize;
	int		cursize;
} sizebuf_t;

void SZ_Alloc (sizebuf_t *buf, int startsize);
void SZ_Clear (sizebuf_t *buf);
void *SZ_GetSpace (sizebuf_t *buf, int length);
void SZ_Write (sizebuf_t *buf, const void *data, int length);
void SZ_Print (sizebuf_t *buf, const char *data);	// strcats onto the sizebuf

//============================================================================

typedef struct link_s
{
	struct link_s	*prev, *next;
} link_t;


void ClearLink (link_t *l);
void RemoveLink (link_t *l);
void InsertLinkBefore (link_t *l, link_t *before);

// (type *)STRUCT_FROM_LINK(link_t *link, type, member)
// ent = STRUCT_FROM_LINK(link,entity_t,order)
// FIXME: remove this mess!
#define	STRUCT_FROM_LINK(l,t,m) ((t *)((byte *)l - offsetof(t,m)))

//============================================================================

#define PTR_IN_RANGE(ptr, begin, end)			(((uintptr_t)(ptr)-(uintptr_t)(begin)) < ((uintptr_t)(end)-(uintptr_t)(begin)))

//============================================================================

// woods #modsmenu #demosmenu (iw)

typedef struct vec_header_t {
	size_t capacity;
	size_t size;
} vec_header_t;

#define VEC_HEADER(v)			(((vec_header_t*)(v))[-1])

#define VEC_PUSH(v,n)			do { Vec_Grow((void**)&(v), sizeof((v)[0]), 1); (v)[VEC_HEADER(v).size++] = (n); } while (0)
#define VEC_POP(v)				do { SDL_assert(v && VEC_HEADER(v).size >= 1); VEC_HEADER(v).size--; } while (0) // woods (iw) #democontrols
#define VEC_POP_N(v,n)			do { SDL_assert(v && VEC_HEADER(v).size >= (n)); VEC_HEADER(v).size -= (n); } while (0) // woods (iw) #democontrols
#define VEC_SIZE(v)				((v) ? VEC_HEADER(v).size : 0)
#define VEC_FREE(v)				Vec_Free((void**)&(v))
#define VEC_CLEAR(v)			Vec_Clear((void**)&(v))

void Vec_Grow(void** pvec, size_t element_size, size_t count);
void Vec_Append(void** pvec, size_t element_size, const void* data, size_t count);
void Vec_Clear(void** pvec);
void Vec_Free(void** pvec);

//============================================================================

extern	qboolean		host_bigendian;

extern	short	(*BigShort) (short l);
extern	short	(*LittleShort) (short l);
extern	int	(*BigLong) (int l);
extern	int	(*LittleLong) (int l);
extern	float	(*BigFloat) (float l);
extern	float	(*LittleFloat) (float l);

//============================================================================

void MSG_WriteChar (sizebuf_t *sb, int c);
void MSG_WriteByte (sizebuf_t *sb, int c);
void MSG_WriteShort (sizebuf_t *sb, int c);
void MSG_WriteLong (sizebuf_t *sb, int c);
void MSG_WriteUInt64 (sizebuf_t *sb, unsigned long long c);
void MSG_WriteInt64 (sizebuf_t *sb, long long c);
void MSG_WriteFloat (sizebuf_t *sb, float f);
void MSG_WriteDouble (sizebuf_t *sb, double f);
void MSG_WriteStringUnterminated (sizebuf_t *sb, const char *s);
void MSG_WriteString (sizebuf_t *sb, const char *s);
void MSG_WriteCoord (sizebuf_t *sb, float f, unsigned int flags);
void MSG_WriteAngle (sizebuf_t *sb, float f, unsigned int flags);
void MSG_WriteAngle16 (sizebuf_t *sb, float f, unsigned int flags); //johnfitz
void MSG_WriteEntity(sizebuf_t *sb, unsigned int index, unsigned int pext2); //spike
struct entity_state_s;
void MSG_WriteStaticOrBaseLine(sizebuf_t *buf, int idx, struct entity_state_s *state, unsigned int protocol_pext2, unsigned int protocol, unsigned int protocolflags); //spike

extern	int			msg_readcount;
extern	qboolean	msg_badread;		// set if a read goes beyond end of message

void MSG_BeginReading (void);
int MSG_ReadChar (void);
int MSG_ReadByte (void);
int MSG_ReadShort (void);
int MSG_ReadLong (void);
unsigned long long MSG_ReadUInt64 (void);
long long MSG_ReadInt64 (void);
float MSG_ReadFloat (void);
double MSG_ReadDouble (void);
const char *MSG_ReadString (void);

float MSG_ReadCoord (unsigned int flags);
float MSG_ReadAngle (unsigned int flags);
float MSG_ReadAngle16 (unsigned int flags); //johnfitz
byte *MSG_ReadData (unsigned int length); // spike
unsigned int MSG_ReadEntity(unsigned int pext2); //spike

void COM_Effectinfo_Enumerate(int (*cb)(const char *pname));	//spike -- for dp compat

//============================================================================

void Q_memset (void *dest, int fill, size_t count);
void Q_memcpy (void *dest, const void *src, size_t count);
void Q_strcpy (char *dest, const char *src);
void Q_strncpy (char *dest, const char *src, int count);
int Q_strlen (const char *str);
char *Q_strrchr (const char *s, char c);
void Q_strcat (char *dest, const char *src);
int Q_strcmp (const char *s1, const char *s2);
int Q_strncmp (const char *s1, const char *s2, int count);
int	Q_atoi (const char *str);
float Q_atof (const char *str);
void Q_ftoa(char *str, float in);
int wildcmp(const char *wild, const char *string);
void Info_RemoveKey(char *info, const char *key);
void Info_SetKey(char *info, size_t infosize, const char *key, const char *val);
const char *Info_GetKey(const char *info, const char *key, char *out, size_t outsize);
void Info_Print(const char *info);
void Info_Enumerate(const char *info, void(*cb)(void *ctx, const char *key, const char *value), void *cbctx);


#include "strl_fn.h"

/* locale-insensitive strcasecmp replacement functions: */
extern int q_strcasecmp (const char * s1, const char * s2);
extern int q_strncasecmp (const char *s1, const char *s2, size_t n);

/* locale-insensitive natural string comparison function */
int q_strnaturalcmp (const char* s1, const char* s2); // woods #iwtabcomplete
int q_sortdemos (const char* s1, const char* s2); // woods #demolistsort

/* locale-insensitive case-insensitive alternative to strstr */
extern char *q_strcasestr(const char *haystack, const char *needle);

/* locale-insensitive strlwr replacement function: */
extern char *q_strlwr (char *str);

/* snprintf, vsnprintf : always use our versions. */
extern int q_snprintf (char *str, size_t size, const char *format, ...) FUNC_PRINTF(3,4);
extern int q_vsnprintf(char *str, size_t size, const char *format, va_list args) FUNC_PRINTF(3,0);

extern char* strremove(char* str, char* sub); // woods
extern char* Q_strcasestr(const char* haystack, const char* needle); // woods
void ServerHistory_Record (const char *server);
void* q_memmem(const void* haystack, size_t haystack_len,
	const void* needle, size_t needle_len); // woods #botdetect

#define strcasecmp brokeninmsvc
#define stricmp brokenportability
#define strncasecmp brokeninmsvc
#define strnicmp brokenportability

//============================================================================

extern	char		com_token[1024];
extern	qboolean	com_eof;

typedef enum // woods (ironwail) #mapdescriptions
{
	CPE_NOTRUNC,					// return parse error in case of overflow
	CPE_ALLOWTRUNC,					// truncate com_token in case of overflow
} cpe_mode;

const char *COM_Parse (const char *data);
const char *COM_ParseEx (const char* data, cpe_mode mode); // woods (ironwail) #mapdescriptions
const char *COM_ParseEscapedQuotes (const char *data);
int COM_WordLength (const char *text);
int COM_AdvanceLineWrapped (const char **text, int maxchars);
void COM_WordWrap (char *dst, const char *src, size_t dstsize, int maxcols);

extern	int		com_argc;
extern	char	**com_argv;

extern	int		safemode;
/* safe mode: in true, the engine will behave as if one
   of these arguments were actually on the command line:
   -nosound, -nocdaudio, -nomidi, -stdvid, -dibonly,
   -nomouse, -nojoy, -nolan
 */

int COM_CheckParm (const char *parm);
int COM_CheckParmNext (int last, const char *parm);

void COM_Init (void);
void COM_InitArgv (int argc, char **argv);
void COM_InitFilesystem (void);
void COM_CheckEnginePak (void);

const char *COM_SkipPath (const char *pathname);
const char *COM_SkipColon (const char* str); // woods #texturepointer
void COM_StripExtension (const char *in, char *out, size_t outsize);
void COM_FileBase (const char *in, char *out, size_t outsize);
void COM_AddExtension (char *path, const char *extension, size_t len);
qboolean COM_DownloadNameOkay(const char *filename);
qboolean COM_DownloadPackageNameOkay(const char *filename);
/* COM_DefaultExtension can be dangerous */
void COM_DefaultExtension (char *path, const char *extension, size_t len); // woods #locext
const char *COM_FileGetExtension (const char *in); /* doesn't return NULL */
void COM_CreatePath (char *path);
void COM_TryCreatePath (char *path);
const char *COM_UserRoot (void);
qboolean COM_BackupsFilePath (char *path, size_t path_size, const char *filename, const char *legacy);
qboolean ZIP_Extract(const char *zipfile, const char *outdir);
qboolean ZIP_ExtractMod(const char *zipfile, const char *outdir);
typedef qboolean (*zip_cancel_fn_t)(void);
qboolean ZIP_ExtractQuietCancellable(const char *zipfile, const char *outdir,
	zip_cancel_fn_t cancel_fn);
const char *ZIP_ExtractError(void);

char *va (const char *format, ...) FUNC_PRINTF(1,2);
// does a varargs printf into a temp buffer

char* COM_TintSubstring(const char* in, const char* substr, char* out, size_t outsize); // woods add filter (ironwail)
char* COM_TintString(const char* in, char* out, size_t outsize); // woods (ironwail)

unsigned COM_HashString (const char *str);
unsigned COM_HashBlock (const void* data, size_t size); // woods #modsmenu (iw)

// localization support for 2021 rerelease version:
void LOC_Init (void);
void LOC_Reload (void);
void LOC_Shutdown (void);
const char* LOC_GetRawString (const char *key);
const char* LOC_GetString (const char *key);
size_t LOC_Format (const char *format, const char* (*getarg_fn)(int idx, void* userdata), void* userdata, char* out, size_t len);
qboolean isSpecialMap (const char* name); // woods for bmodels
qboolean FS_IsCaseSensitive(void); // woods #filesystemsens

// Unicode
size_t UTF8_WriteCodePoint(char* dst, size_t maxbytes, uint32_t codepoint); // woods #serversmenu (ironwail)
// Lossy UTF-8 -> classic Quake ASCII; returns bytes written, excluding NUL.
// src must be NUL-terminated UTF-8, not legacy Quake text. Buffers must not overlap.
// Always terminates when dstsize > 0; truncates at whole replacement boundaries.
size_t UTF8_ToQuake (char *dst, size_t dstsize, const char *src);
// Convert one codepoint and advance src; ignored modifiers produce empty output.
#define UTF8_QUAKE_BUFSIZE 9
size_t UTF8_ToQuakeChar (char dst[UTF8_QUAKE_BUFSIZE], const char **src);

#define CIF_CHAT  (1<<0) // set this flag if user is in console, mm1, mm2 etc but not in game -- woods #chatinfo
#define CIF_AFK   (1<<1) // set this flag if app loses focus, ie alt+tab -- woods #chatinfo

void SetChatInfo (int flags); // woods #chatinfo
int LevenshteinDistance (const char* s, const char* t); // woods -- #smartquit

//============================================================================

// QUAKEFS
#ifdef _WIN32
	#define qofs_t __int64	//LLP64 sucks and needs clumsy workarounds.
	#define fseek _fseeki64
	#define ftell _ftelli64
#elif _POSIX_C_SOURCE >= 200112L
	#define qofs_t off_t	//posix has its own LFS support for 32bit systems.
	#define fseek fseeko
	#define ftell ftello
#else
	#define qofs_t long		//LP64 just makes more sense. everything just works.
#endif
#define qofs_Make(low,high) ((unsigned int)(low) | ((qofs_t)(high)<<32))

typedef struct
{
	char	name[MAX_QPATH];
	qofs_t	filepos, filelen;
	qofs_t	deflatedsize;
} packfile_t;

typedef struct pack_s
{
	char	filename[MAX_OSPATH];
	int		handle;
	int		numfiles;
	time_t	mtime;
	packfile_t	*files;

	//tb -- hashed filename lookup, built once when the pack is loaded (COM_BuildPackHash)
	int		*hash_chains;	// [hash_size] head index+1 into files[], 0 = empty bucket
	int		*hash_next;	// [numfiles] next index+1 within the same bucket, 0 = end
	unsigned int	hash_size;	// bucket count, power of two
} pack_t;

void COM_BuildPackHash (pack_t *pack);

typedef struct searchpath_s
{
	unsigned int path_id;	// identifier assigned to the game directory
					// Note that <install_dir>/game1 and
					// <userdir>/game1 have the same id.
	char	filename[MAX_OSPATH];
	char	purename[MAX_OSPATH];	// 'gamedir[/foo.pak]'
	const char *gamedir;		// logical gamedir, borrowed from its root search path's purename
	pack_t	*pack;			// only one of filename / pack will be used
	struct searchpath_s	*next;
} searchpath_t;

extern searchpath_t *com_searchpaths;
extern searchpath_t *com_base_searchpaths;

extern qofs_t com_filesize;
struct cache_user_s;

extern	char	com_basedir[MAX_OSPATH];
extern	char	com_gamedir[MAX_OSPATH];
extern	int	file_from_pak;	// global indicating that file came from a pak
extern	const searchpath_t *com_last_searchpath;	// winning mount of the last COM_FindFile hit
const char *COM_GetMissingPakHint(void);

typedef enum web_download_result_e
{
	WEB_DOWNLOAD_RESULT_NONE,
	WEB_DOWNLOAD_RESULT_SUCCESS,
	WEB_DOWNLOAD_RESULT_NOT_FOUND,
	WEB_DOWNLOAD_RESULT_TRANSIENT,
	WEB_DOWNLOAD_RESULT_INVALID
} web_download_result_t;

typedef enum com_negative_cache_result_e
{
	COM_NEGATIVE_CACHE_MISSING,
	COM_NEGATIVE_CACHE_TRANSIENT
} com_negative_cache_result_t;

typedef struct com_negative_cache_entry_s com_negative_cache_entry_t;

typedef struct com_negative_cache_s
{
	com_negative_cache_entry_t *entries;
	qboolean loaded;
	qboolean dirty;
} com_negative_cache_t;

typedef qboolean (*com_negative_cache_validate_fn)(const char *key1, const char *key2, void *ctx);

typedef struct com_negative_cache_config_s
{
	const char *filename;
	int schema_version;
	long max_file_size;
	const char *key1_name;
	const char *key2_name;
	size_t max_key1_len;
	size_t max_key2_len;
	const char *metadata_name;
	const char *metadata_value;
	com_negative_cache_validate_fn validate;
	void *validate_ctx;
} com_negative_cache_config_t;

void COM_NegativeCache_Free(com_negative_cache_t *cache);
qboolean COM_NegativeCache_ShouldSkip(com_negative_cache_t *cache, const com_negative_cache_config_t *config,
	const char *key1, const char *key2, time_t now, time_t *next_retry);
qboolean COM_NegativeCache_Update(com_negative_cache_t *cache, const com_negative_cache_config_t *config,
	const char *key1, const char *key2, com_negative_cache_result_t result, time_t now,
	time_t missing_retry_seconds, time_t transient_retry_seconds);
void COM_NegativeCache_Remove(com_negative_cache_t *cache, const com_negative_cache_config_t *config,
	const char *key1, const char *key2);
void COM_NegativeCache_SaveIfDirty(com_negative_cache_t *cache, const com_negative_cache_config_t *config);

/* engine-only listing flag: QC's search_begin owns the low bits of flags */
#define COM_LIST_NODIRS	(1u<<16)	// skip directories and other non-file entries
void COM_ListSystemFiles(void *ctx, const char *gamedir, const char *ext, qboolean (*cb)(void *ctx, const char *fname));
void COM_ListAllFiles(void *ctx, const char *pattern, qboolean (*cb)(void *ctx, const char *fname, time_t mtime, size_t fsize, searchpath_t *spath), unsigned int flags, const char *pkgfilter);
void COM_QCListFiles(void *ctx, const char *pattern, qboolean (*cb)(void *ctx, const char *fname, time_t mtime, size_t fsize, searchpath_t *spath), unsigned int flags, const char *pkgfilter, qboolean server);
const char *COM_GetGameNames(qboolean full);
qboolean COM_GameDirMatches(const char *tdirs);
qboolean COM_ResolveGameDir(const char *game, char *resolved, size_t resolved_size);
qboolean COM_ResolveGameDirPath(const char *game, char *resolved, size_t resolved_size);
qboolean COM_RemoveTree(const char *path);
qboolean COM_GameDirHasPlayableContent(const char *game_path);
qboolean COM_GameDirNameHasPlayableContent(const char *game);
qboolean COM_GameDirNameHasCTFInstall(const char *game);
qboolean COM_FindLooseFileInOtherGameDirs(const char *relpath, const char *companion, char *out, size_t outsize); // woods #siblingcopy
qboolean COM_PackFileHeaderOkay(const char *path); // woods #siblingcopy
qboolean COM_DetectGameDescription(const char *game, char *description, size_t description_size);
void COM_SetModvoteAutostart(void);
void COM_RemoveDownloadTempFiles(void);
void COM_AddDownloadedPackage(const char *relative_path);
void COM_RemoveDownloadedPackage(const char *relative_path);
qboolean COM_IsPackageExtension(const char *extension);

/* The following FS_*() stdio replacements are necessary if one is
 * to perform non-sequential reads on files reopened on pak files
 * because we need the bookkeeping about file start/end positions.
 * A handle owns either its disk stream or an inflated archive entry. */

typedef struct _fshandle_t
{
	FILE *file;
	byte *memory;
	qofs_t start;	/* file or data start position */
	qofs_t length;	/* file or data size */
	qofs_t pos;	/* current position relative to start */
} fshandle_t;

qboolean FS_InitRead(fshandle_t *fh, FILE *file, qofs_t length);
static inline qboolean FS_IsOpen(const fshandle_t *fh)
{
	return fh->file || fh->memory;
}
size_t FS_fread(void *ptr, size_t size, size_t nmemb, fshandle_t *fh);
int FS_fseek(fshandle_t *fh, qofs_t offset, int whence);
qofs_t FS_ftell(fshandle_t *fh);
void FS_rewind(fshandle_t *fh);
int FS_feof(fshandle_t *fh);
int FS_ferror(fshandle_t *fh);
void FS_clearerr(fshandle_t *fh);
int FS_fclose(fshandle_t *fh);
FILE *COM_TempFile(void);	// anonymous, deleted on close; Windows-safe tmpfile()
int FS_fgetc(fshandle_t *fh);
char *FS_fgets(char *s, int size, fshandle_t *fh);
qofs_t FS_filelength (fshandle_t *fh);


pack_t *FSZIP_LoadArchive (const char *packfile);
byte *FSZIP_Inflate(FILE *src, qofs_t srcsize, qofs_t outsize, const char *entryname);

qboolean COM_OpenPackEntry(const pack_t *pack, const packfile_t *entry, fshandle_t *file);

qboolean COM_WriteFile (const char *filename, const void *data, int len);
int COM_OpenFile (const char *filename, int *handle, unsigned int *path_id);
int COM_FOpenFile (const char *filename, fshandle_t *file, unsigned int *path_id);
int COM_FOpenFileCandidates (const char *const *filenames, int count, fshandle_t *file, unsigned int *path_id, unsigned int min_path_id);
void COM_BeginLoadCache (void);
void COM_EndLoadCache (void);
void COM_AbortLoadCache (void);
void COM_InvalidateLoadCache (void);
void COM_MarkLoadCacheStale (void);
qboolean COM_FileExists (const char *filename, unsigned int *path_id);
const searchpath_t *COM_FileSearchPath (const char *filename); // valid until the search paths change
FILE *COM_OpenGameWrite(const char *name, qboolean append);
FILE *COM_OpenGameWriteNew(const char *name, qboolean *exists);

// QuakeC accepts virtual names only. Read results are 1 (open), 0 (absent),
// or -1 (rejected). The stream starts at the file's data and size bounds it.
int COM_QCOpenRead(const char *name, qboolean server, fshandle_t *file, size_t *size);
int COM_QCOpenSearchFile(const searchpath_t *mount, const char *name, qboolean server, fshandle_t *file, size_t *size);
char *COM_QCLoadFile(const char *name, qboolean server, size_t limit);
const char *COM_QCFileGameDir(const char *name, qboolean server);
qboolean COM_QCLooseFileExists(const char *name, qboolean server);
FILE *COM_QCOpenWrite(const char *name, qboolean append);
#ifndef _WIN32
int COM_QCRemoveFile(const char *name);
int COM_QCRenameFile(const char *oldname, const char *newname);
int COM_QCCopyFile(const char *name, const char *newname, qboolean server);
#endif

qboolean COM_ConfigFileUsesConfigsDir (const char *filename);
qboolean COM_ConfigFilePrefersConfigsDir (const char *filename);
void COM_ConfigFileEffectivePath (const char *filename, char *path, size_t path_size);
qboolean COM_ConfigFileExists (const char *filename, unsigned int *path_id);
qboolean COM_ExecConfigFile (const char *filename);
void COM_CloseFile (int h);

// these procedures open a file using COM_FindFile and loads it into a proper
// buffer. the buffer is allocated with a total size of com_filesize + 1. the
// procedures differ by their buffer allocation method.
byte *COM_LoadHunkFile (const char *path, unsigned int *path_id);
	// allocates the buffer on the hunk.
byte *COM_LoadMallocFile (const char *path, unsigned int *path_id);
	// allocates the buffer on the system mem (malloc).

// Opens the given path directly, ignoring search paths.
// Returns NULL on failure, or else a '\0'-terminated malloc'ed buffer.
// Loads in "t" mode so CRLF to LF translation is performed on Windows.
byte *COM_LoadMallocFile_TextMode_OSPath (const char *path, long *len_out);

// Attempts to parse an int, followed by a newline.
// Returns advanced buffer position.
// Doesn't signal parsing failure, but this is not needed for savegame loading.
const char *COM_ParseIntNewline(const char *buffer, int *value);

// Attempts to parse a float followed by a newline.
// Returns advanced buffer position.
const char *COM_ParseFloatNewline(const char *buffer, float *value);
const char *COM_ParseDoubleNewline(const char *buffer, double *value);

// Parse a string of non-whitespace into com_token, then tries to consume a
// newline. Returns advanced buffer position.
const char *COM_ParseStringNewline(const char *buffer);


#define	FS_ENT_NONE		(0)
#define	FS_ENT_FILE		(1 << 0)
#define	FS_ENT_DIRECTORY	(1 << 1)



extern struct cvar_s	registered;
extern qboolean		standard_quake, rogue, hipnotic, mg3;
extern qboolean		fitzmode;
	/* if true, run in fitzquake mode disabling custom quakespasm hacks */

#endif	/* _Q_COMMON_H */
