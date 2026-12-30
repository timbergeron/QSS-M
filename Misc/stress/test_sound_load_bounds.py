"""Load sounds with bad rates, lengths and loops through the real loader.

Compiles all of snd_mem.c and BGM_UpdateStream under ASan/UBSan. A bad file is
refused; a good one gets a cache of exactly the size it fills and never a loop
start at or past its end, which the mixer could not advance past.
Requires a C compiler; optionally pass a Quake source directory to test instead.
"""
from pathlib import Path
import os
import shlex
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
QUAKE = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "Quake"
mem = (QUAKE / "snd_mem.c").read_text(encoding="utf-8")
mem = mem[mem.index('#include "snd_codec.h"') + len('#include "snd_codec.h"'):]
header = (QUAKE / "q_sound.h").read_text(encoding="utf-8")
bgm = (QUAKE / "bgmusic.c").read_text(encoding="utf-8")


def function(text, signature):
    start = text.index(signature)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + "\n"


opening = function(bgm, "static qboolean BGM_StreamSupported(") + function(bgm, "static snd_stream_t *BGM_OpenStream(") \
    if "BGM_OpenStream" in bgm else "#define BGM_OpenStream S_CodecOpenStreamType\n"     # older sources

source = r'''
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
typedef int qboolean;
typedef unsigned char byte;
typedef long long qofs_t;
#define true 1
#define false 0
#define q_min(a,b) ((a)<(b)?(a):(b))
#define q_strncasecmp strncasecmp
#define WAV_FORMAT_PCM 1
#define MAX_RAW_SAMPLES 8192
#define Con_Printf(...) ((void)0)
#define Con_DPrintf2(...) ((void)0)
#define Con_Warning(...) ((void)0)
typedef struct { void *data; } cache_user_t;
typedef struct { char name[64]; cache_user_t cache; const void *source; } sfx_t;
''' + header[header.rindex("typedef struct", 0, header.index("} sfxcache_t;")):header.index("} sfxcache_t;")] + "} sfxcache_t;\n" \
    + header[header.rindex("typedef struct", 0, header.index("} wavinfo_t;")):header.index("} wavinfo_t;")] + r'''} wavinfo_t;
typedef struct { int rate, width, channels; } snd_info_t;
enum { STREAM_PLAY };
typedef struct { snd_info_t info; int status; float volume; } snd_stream_t;
static struct { int speed; } dma = {44100}, *shm = &dma;
static struct { qboolean suppress_precache_miss_warnings; int suppressed_sound_precache_warnings; } cl;
static struct { float value; } loadas8bit, bgmvolume = {1};
static struct { int position_samples; } bgmpreview;
static qboolean host_bigendian, file_from_pak, muted;
static const void *com_last_searchpath;
static qofs_t com_filesize;
static snd_stream_t *codec;
static byte *file;
static int allocated, codec_bytes, s_rawend, paintedtime;
static short LittleShort(short v) { return v; }
static size_t q_strlcpy(char *d, const char *s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
static size_t q_strlcat(char *d, const char *s, size_t n) { size_t l = strlen(d); return l + q_strlcpy(d + l, s, n - l); }
static const char *COM_FileGetExtension(const char *s) { return strrchr(s, '.') + 1; }
static byte *COM_LoadMallocFile(const char *n, unsigned int *id) {
    (void)n; (void)id; byte *b = malloc(com_filesize); memcpy(b, file, com_filesize); return b;
}
static void FMod_CheckModel(const char *n, const void *d, size_t l) { (void)n; (void)d; (void)l; }
static void *Cache_Check(cache_user_t *c) { return c->data; }
static void Cache_Free(cache_user_t *c) { free(c->data); c->data = NULL; }
static void *Cache_Alloc(cache_user_t *c, int size, const char *n, void *o) {
    (void)n; (void)o;
    if (size <= 0) { puts("FATAL Cache_Alloc size"); exit(0); }
    allocated = size; return c->data = malloc(size);
}
static snd_stream_t *S_CodecOpenStreamExt(const char *n, qboolean l) { (void)n; (void)l; return codec; }
static snd_stream_t *S_CodecOpenStreamType(const char *n, unsigned int t, qboolean l) { (void)n; (void)t; (void)l; return codec; }
static void S_CodecCloseStream(snd_stream_t *s) { (void)s; }
static int S_CodecRewindStream(snd_stream_t *s) { (void)s; return 0; }
static int S_CodecReadStream(snd_stream_t *s, int bytes, void *buffer) {
    (void)s;
    if (bytes <= 0) { puts("FATAL read size"); exit(0); }
    bytes = q_min(bytes, codec_bytes); memset(buffer, 1, bytes); return bytes; /* ASan checks the size */
}
static void S_RawSamples(int samples, int rate, int width, int channels, byte *data, float volume) {
    (void)rate; (void)width; (void)channels; (void)data; (void)volume; s_rawend += q_min(samples, 512) + 1;
}
sfxcache_t *S_LoadSound(sfx_t *s);
wavinfo_t GetWavinfo(const char *name, byte *wav, qofs_t wavlength);
''' + mem + opening + function(bgm, "static qboolean BGM_UpdateStream(snd_stream_t *stream, qboolean loop, float gain,") + r'''
int main(int argc, char **argv) {
    static sfx_t sfx; static snd_stream_t stream;
    if (argc == 2) {                                    /* a WAV file */
        FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); com_filesize = ftell(f); rewind(f);
        file = malloc(com_filesize); if (fread(file, 1, com_filesize, f) != (size_t)com_filesize) return 2;
        fclose(f); strcpy(sfx.name, "test.wav");
    } else {                                            /* rate width channels bytes, decoded or streamed */
        stream.info.rate = atoi(argv[2]); stream.info.width = atoi(argv[3]);
        stream.info.channels = atoi(argv[4]); codec_bytes = atoi(argv[5]);
        codec = &stream; strcpy(sfx.name, "test.ogg");
        if (!strcmp(argv[1], "open")) { puts(BGM_OpenStream("test.ogg", 0, false) ? "ok" : "refused"); return 0; }
        if (!strcmp(argv[1], "music")) { BGM_UpdateStream(&stream, false, 1, false); puts("ok"); return 0; }
    }
    sfxcache_t *sc = S_LoadSound(&sfx);
    if (!sc) { puts("refused"); return 0; }
    if (allocated != (int)sizeof(sfxcache_t) + sc->length * sc->width) { puts("FATAL cache size"); return 0; }
    printf("%d %d\n", sc->length, sc->loopstart);
    dma.speed = 0; if (S_LoadSound(&sfx)) { puts("FATAL no output rate"); return 0; }
    shm = NULL; if (S_LoadSound(&sfx)) { puts("FATAL no device"); return 0; }
    return 0;
}
'''


def chunk(name, data):
    return name + struct.pack("<I", len(data)) + data + b"\0" * (len(data) & 1)


def wav(rate, bits, channels, frames, loop=None, mark=None, data=True):
    size = bits // 8 * channels
    out = b"WAVE" + chunk(b"fmt ", struct.pack("<HHiiHH", 1, channels, rate, 0, size, bits))
    if loop is not None:
        out += chunk(b"cue ", struct.pack("<IIi4sIIi", 1, 1, 0, b"data", 0, 0, loop))
    if mark is not None:
        out += chunk(b"LIST", b"adtl" + b"ltxt" + struct.pack("<IIi4s", 20, 1, mark, b"mark") + b"\0" * 8)
    return chunk(b"RIFF", out + (chunk(b"data", b"\x80" * (frames * size)) if data else b""))


INT_MAX = 2**31 - 1
# output rate is 44100; expected: "length loopstart" or "refused"
cases = {
    "plain": (wav(22050, 16, 1, 1000), "2000 -1"),
    "loop": (wav(22050, 16, 1, 1000, 10), "2000 20"),
    "stereo": (wav(44100, 16, 2, 500), "500 -1"),
    "stereo loop": (wav(44100, 16, 2, 500, 300), "500 300"),
    "stereo loop with mark": (wav(44100, 16, 2, 500, 100, 300), "400 100"),
    "stereo loop past its end": (wav(44100, 16, 2, 500, 700), "500 -1"),
    "loop start rounded onto the end": (wav(88200, 16, 1, 11, 10), "5 -1"),
    "loop with an empty mark": (wav(22050, 16, 1, 1000, 10, 0), "2000 20"),
    "loop and mark but no data": (wav(44100, 16, 1, 0, 10, 50000, data=False), "refused"),
    "stereo shrunk to nothing": (wav(88200, 16, 2, 1, 0), "refused"),
    "mono shrunk to nothing": (wav(88200, 8, 1, 1, 0), "refused"),
    "empty": (wav(44100, 8, 1, 0), "refused"),
    "zero rate 8-bit": (wav(0, 8, 1, 1000), "refused"),
    "zero rate 16-bit": (wav(0, 16, 1, 1000), "refused"),
    "negative rate": (wav(-5, 16, 1, 1000), "refused"),
    "too long at 1 Hz": (wav(1, 16, 1, 60000), "refused"),
    "highest rate": (wav(INT_MAX, 16, 1, 1000), "refused"),
    "no channels": (wav(44100, 16, 0, 1000), "refused"),
    "three channels": (wav(44100, 16, 3, 1000), "refused"),
    "decoded": ("sfx 22050 2 2 4000", "2000 -1"),
    "decoded zero rate": ("sfx 0 2 1 4000", "refused"),
    "decoded too long": ("sfx 1 2 1 200000", "refused"),
    "decoded no channels": ("sfx 44100 2 0 4000", "refused"),
    "decoded 24-bit": ("sfx 44100 3 1 6000", "refused"),
    "decoded six channels": ("sfx 44100 2 6 12000", "refused"),
    "music": ("music 44100 2 2 1000000", "ok"),
    "music at a negative rate": ("music -44100 2 2 1000000", "ok"),
    "music at a high rate": ("music 400000 2 2 1000000", "ok"),
    "music at the highest rate": (f"music {INT_MAX} 2 2 1000000", "ok"),
    "open music": ("open 384000 2 2 0", "ok"),
    "open music above the highest rate": ("open 384001 2 2 0", "refused"),
    "open music without a rate": ("open 0 2 2 0", "refused"),
    "open six channel music": ("open 48000 2 6 0", "refused"),
}
failures = []
with tempfile.TemporaryDirectory(prefix="qssm-sound-bounds-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    subprocess.run([*compiler, "-std=gnu11", "-g", "-O1", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "test.c", "-o", "test"], cwd=work, check=True)
    for name, (sound, expected) in cases.items():
        arguments = sound.split() if isinstance(sound, str) else [str(work / "test.wav")]
        if isinstance(sound, bytes):
            (work / "test.wav").write_bytes(sound)
        run = subprocess.run([str(work / "test"), *arguments], capture_output=True, text=True, timeout=20)
        result = run.stdout.strip() if run.returncode == 0 else next(
            (line for line in run.stderr.splitlines() if "ERROR" in line or "runtime error" in line), run.returncode)
        if result != expected:
            failures.append(f"{name}: expected {expected}, got {result}")
if failures:
    sys.exit("FAIL:\n" + "\n".join(failures))
print(f"PASS: {len(cases)} sound loading cases")
