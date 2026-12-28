"""Exercise the actual file savers against real write failures under ASan/UBSan.

Run: python3 Misc/stress/test_save_failures.py
Requires a C compiler and a POSIX system. A file size limit makes the C library's own
fwrite and fclose fail; only console output and string helpers are stubbed.
"""

from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def functions(path, *declarations):
    source = (ROOT / "Quake" / path).read_text()
    out = ""
    for declaration in declarations:
        start = source.index(declaration)
        out += source[start:source.index("\n}", start) + 2] + "\n"
    return out


source = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef unsigned char byte;
typedef int qboolean;
enum { false, true };
#define MAX_OSPATH 1024
#define MAX_LOC_NAME 48
#define LittleLong(x) (x)
#define Q_rint(x) ((int)lrint(x))
#define q_snprintf snprintf
#define q_strlcpy(d, s, n) snprintf(d, n, "%s", s)
#define q_strlcat(d, s, n) strncat(d, s, (n) - strlen(d) - 1)
#define Sys_Printf(...) ((void)0)
#define Con_SafePrintf Con_Printf
#define Con_LinkPrintf(link, ...) Con_Printf(__VA_ARGS__)
#define COM_DefaultExtension(p, e, n) q_strlcat(p, e, n)
typedef struct locdata_s { float coord[3]; char *name; struct locdata_s *next; } locdata_t;
static char com_gamedir[MAX_OSPATH], console[4096];
static locdata_t loc = { {1, 2, 3}, "quad", NULL }, *locdata = &loc;
static int loc_count = 1, reloads;
static struct { char mapname[64]; } cl = { "dm3" };
static struct { int state; } cls = { 1 };
static struct { float value; } cl_contentfilter;
enum { ca_disconnected, FS_ENT_FILE = 1, FS_ENT_DIRECTORY = 2 };
#define q_strcasecmp strcasecmp
#define q_strcasestr strcasestr
#define TARGAHEADERSIZE 18
#define Q_memset memset
static const char *arg = "dm3";
static qboolean untrusted;
static qboolean Cmd_IsUntrusted(void) { return untrusted; }
static const char *arg2;
static int Cmd_Argc(void) { return arg2 ? 3 : 2; }
static const char *Cmd_Argv(int i) { return i == 2 ? arg2 : arg; }
static void LOC_LoadLocations(void) { reloads++; }
static void Con_Printf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(console + strlen(console), sizeof(console) - strlen(console), fmt, args);
    va_end(args);
}
static void COM_MarkLoadCacheStale(void) {}
static unsigned long Sys_GetProcessId(void) { return 1; }
static void Sys_mkdir(const char *path) { (void)path; assert(!"fatal mkdir used by a save"); }
void COM_TryCreatePath(char *path);
static int Sys_FileType(const char *path) {
    struct stat st;
    return stat(path, &st) ? 0 : S_ISDIR(st.st_mode) ? FS_ENT_DIRECTORY : FS_ENT_FILE;
}

// imagedump: two textures, pixels from a stub instead of GL, PNG/JPG encoders left out
enum { SRC_INDEXED = 1, TEXPREF_ALPHA = 1, GL_PACK_ALIGNMENT, GL_TEXTURE_2D, GL_RGBA, GL_RGB, GL_UNSIGNED_BYTE };
typedef struct gltexture_s {
    struct gltexture_s *next;
    char name[64];
    int source_format, flags;
    unsigned width, height, source_width, source_height;
} gltexture_t;
static gltexture_t tex2 = { NULL, "gfx.wad:conchars", SRC_INDEXED, 0, 64, 64, 64, 64 };
static gltexture_t tex1 = { &tex2, "maps/dm3.bsp:wall", SRC_INDEXED, 0, 64, 64, 64, 64 };
static gltexture_t *active_gltextures = &tex1;
static const char *COM_SkipPath(const char *path) { return path; }
static void GL_Bind(gltexture_t *glt) { (void)glt; }
static void glPixelStorei(int a, int b) { (void)a; (void)b; }
static void glGetTexImage(int t, int l, int f, int y, void *out) { memset(out, 7, 64 * 64 * 3); }
static byte *TexMgr_LoadIndexedSource(gltexture_t *glt) { return calloc(glt->source_width, glt->source_height); }
static const char *TexMgr_ImageDump_FormatForArg(const char *a) {
    return !strcmp(a, "lmp") || !strcmp(a, "tga") || !strcmp(a, "png") || !strcmp(a, "jpg") ? a : NULL;
}
qboolean Image_WriteTGA_OSPath (const char *path, byte *data, int width, int height, int bpp, qboolean upsidedown);
static qboolean Image_WritePNG_OSPath(const char *path, byte *data, int w, int h, int bpp, qboolean u, char *e, size_t n) {
    return Image_WriteTGA_OSPath(path, data, w, h, bpp, u);
}
static qboolean Image_WriteJPG_OSPath(const char *path, byte *data, int w, int h, int bpp, int q, qboolean u) {
    return Image_WriteTGA_OSPath(path, data, w, h, bpp, u);
}
''' + functions("common.c", "static void COM_TryMkdir (", "static FILE *COM_OpenExclusiveTemp (",
                "qboolean COM_WriteFile (",
                "static void COM_CreatePathWith (", "void COM_TryCreatePath (") \
  + functions("image.c", "qboolean Image_WriteLMP (", "qboolean Image_WriteTGA (",
              "qboolean Image_WriteTGA_OSPath (", "qboolean Image_WriteJPG (", "qboolean Image_WritePNG (") \
  + functions("gl_texmgr.c", "static qboolean TexMgr_WriteImageDump (", "static void TexMgr_SanitizeDumpName (",
              "static void TexMgr_Imagedump_f (") \
  + functions("location.c", "qboolean TP_SaveLocFile (", "void TP_SaveLocFile_f (") + r'''
static byte big[200000];
static long size(const char *name) {
    char path[2 * MAX_OSPATH];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", com_gamedir, name);
    return stat(path, &st) ? -1 : (long)st.st_size;
}
static void put(const char *name, const char *text) {
    char path[2 * MAX_OSPATH];
    snprintf(path, sizeof(path), "%s/%s", com_gamedir, name);
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static int leftovers(void) {
    int count = 0;
    DIR *dir = opendir(com_gamedir);
    for (struct dirent *e; (e = readdir(dir)) != NULL; ) count += strstr(e->d_name, ".tmp-") != NULL;
    closedir(dir);
    return count;
}
static int mode(const char *name) {
    char path[2 * MAX_OSPATH];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", com_gamedir, name);
    assert(!lstat(path, &st));
    return S_ISLNK(st.st_mode) ? -1 : st.st_mode & 0777;
}
static void limit(rlim_t bytes) {
    struct rlimit r;
    getrlimit(RLIMIT_FSIZE, &r);
    r.rlim_cur = bytes;
    assert(!setrlimit(RLIMIT_FSIZE, &r));
}
static void saveloc(void) { console[0] = 0; reloads = 0; TP_SaveLocFile_f(); }
static void imagedump(const char *format, const char *filter) {
    const char *old = arg;
    console[0] = 0;
    arg = format;
    arg2 = filter;
    TexMgr_Imagedump_f();
    arg = old;
    arg2 = NULL;
}
int main(int argc, char **argv) {
    static const char *formats[] = { "lmp", "tga", "png", "jpg" };
    char longname[MAX_OSPATH + 8];
    (void)argc;
    signal(SIGXFSZ, SIG_IGN);

    // a game folder that doesn't exist yet
    snprintf(com_gamedir, sizeof(com_gamedir), "%s/new/mod", argv[1]);
    saveloc();
    assert(size("locs/dm3.loc") > 0 && strstr(console, "locations saved") && reloads == 1);
    assert(COM_WriteFile("maps/a.ent", big, sizeof(big)) && size("maps/a.ent") == sizeof(big));
    assert(COM_WriteFile("maps/empty.ent", big, 0) && size("maps/empty.ent") == 0);
    assert(Image_WriteLMP("dump/a.lmp", big, 400, 500) && size("dump/a.lmp") == 200008);

    for (int i = 0; i < 4; i++) {
        imagedump(formats[i], NULL);
        assert(strstr(console, "dumped 2 textures"));
        imagedump(formats[i], "nothing");
        assert(strstr(console, "no textures matched"));
    }

    // files that happen to use a temporary name are never touched, even through a link
    char path[2 * MAX_OSPATH], taken[MAX_OSPATH];
    put("own.txt.tmp", "mine");
    put("victim", "mine");
    time_t now = time(NULL);
    for (int t = 0; t < 3; t++)
        for (unsigned long n = 0; n < 40; n++) {
            snprintf(taken, sizeof(taken), "own.txt.tmp-1-%lx-%lu", (unsigned long)now + t, n);
            snprintf(path, sizeof(path), "%s/%s", com_gamedir, taken);
            if (n & 1) assert(!symlink("victim", path));
            else put(taken, "mine");
        }
    assert(COM_WriteFile("own.txt", big, 100) && size("own.txt") == 100);
    assert(size("own.txt.tmp") == 4 && size("victim") == 4 && leftovers() == 120);
    for (int t = 0; t < 3; t++)
        for (unsigned long n = 0; n < 40; n++) {
            snprintf(path, sizeof(path), "%s/own.txt.tmp-1-%lx-%lu", com_gamedir, (unsigned long)now + t, n);
            assert(!unlink(path));
        }

    // new files follow the umask; replaced files keep their mode, links and write protection
    umask(022);
    assert(COM_WriteFile("mode", big, 10) && mode("mode") == 0644);
    snprintf(path, sizeof(path), "%s/mode", com_gamedir);
    assert(!chmod(path, 0660) && COM_WriteFile("mode", big, 20) && mode("mode") == 0660 && size("mode") == 20);
    snprintf(path, sizeof(path), "%s/link", com_gamedir);
    assert(!symlink("mode", path) && COM_WriteFile("link", big, 30) && mode("link") == -1 && size("mode") == 30);
    snprintf(path, sizeof(path), "%s/mode", com_gamedir);
    if (geteuid()) {
        assert(!chmod(path, 0444) && !COM_WriteFile("mode", big, 40));
        assert(size("mode") == 30 && mode("mode") == 0444);
    }

    // only regular files are replaced
    snprintf(path, sizeof(path), "%s/fifo", com_gamedir);
    assert(!mkfifo(path, 0666) && !COM_WriteFile("fifo", big, 1));
    struct stat st;
    assert(!lstat(path, &st) && S_ISFIFO(st.st_mode));
    assert(!COM_WriteFile("locs", big, 1) && size("locs/dm3.loc") > 0 && !leftovers());

    // a server can't write files through saveloc
    untrusted = true;
    arg = "../autoexec.cfg";
    saveloc();
    assert(strstr(console, "blocked") && size("autoexec.cfg") == -1 && size("autoexec.cfg.loc") == -1);
    imagedump("tga", NULL);
    assert(strstr(console, "blocked") && !strstr(console, "dumped"));
    untrusted = false;
    arg = "dm3";

    // paths that don't fit are refused rather than cut short
    memset(longname, 'a', sizeof(longname));
    longname[sizeof(longname) - 1] = 0;
    assert(!COM_WriteFile(longname, big, 1) && !Image_WriteLMP(longname, big, 1, 1));
    assert(!COM_WriteFile("negative", big, -1) && !COM_WriteFile("null", NULL, 1));
    assert(!Image_WriteLMP("null.lmp", NULL, 1, 1) && !Image_WriteLMP("huge.lmp", big, 65536, 65536));

    // a small file only fails when it is closed, a large one while it is written
    assert(COM_WriteFile("small", big, 50));
    long before = size("locs/dm3.loc");
    limit(4);
    assert(!COM_WriteFile("small", big, 100) && size("small") == 50 && !leftovers());
    assert(!Image_WriteLMP("small.lmp", big, 10, 10) && size("small.lmp") == -1);
    saveloc();
    assert(strstr(console, "couldn't save") && !strstr(console, "locations saved") && !reloads);
    assert(size("locs/dm3.loc") == before); // the last good save survives
    for (int i = 0; i < 4; i++) {
        imagedump(formats[i], NULL);
        assert(strstr(console, "Couldn't create") && strstr(console, "couldn't dump any") && !strstr(console, "no textures"));
    }
    limit(1000);
    assert(!COM_WriteFile("big", big, sizeof(big)) && size("big") == -1 && !leftovers());
    assert(!Image_WriteLMP("big.lmp", big, 400, 500) && size("big.lmp") == -1);
    limit(RLIM_INFINITY);

    // directories that can't be created: a file is in the way, then no permission
    assert(COM_WriteFile("blocked", big, 1) && !COM_WriteFile("blocked/x", big, 1));
    assert(size("blocked") == 1);
    if (geteuid()) {
        snprintf(com_gamedir, sizeof(com_gamedir), "%s/readonly", argv[1]);
        assert(!mkdir(com_gamedir, 0555));
        saveloc();
        assert(strstr(console, "couldn't save") && !strstr(console, "locations saved") && !reloads);
        assert(!Image_WriteLMP("dump/a.lmp", big, 1, 1));
        for (int i = 0; i < 4; i++) {
            imagedump(formats[i], NULL);
            assert(!strcmp(strstr(console, "couldn't create"), console) && !strstr(console, "textures"));
        }
        // the game folder itself is missing and can't be made
        strcat(com_gamedir, "/missing");
        imagedump("tga", NULL);
        assert(strstr(console, "couldn't create"));
    }
    puts("PASS: save success, failure and missing folder cases");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "test.c").write_text(source)
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-g", "-O1", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    str(tmp / "test.c"), "-lm", "-o", str(tmp / "test")], check=True)
    (tmp / "data").mkdir()
    subprocess.run([str(tmp / "test"), str(tmp / "data")], check=True)
