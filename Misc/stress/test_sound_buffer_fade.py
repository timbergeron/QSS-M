"""Compile the real buffer clear: what is about to play fades out, the rest goes silent.

Covers 8 and 16 bit rings, every kind of wraparound, little or nothing mixed
ahead, repeated clears, the immediate clear used to block the device, and the
filters, which must not play the end of the old sound into the silence.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
dma = (ROOT / "Quake/snd_dma.c").read_text()
mix = (ROOT / "Quake/snd_mix.c").read_text()


def function(text, signature):
    start = text.index(signature + "\n{")
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + "\n"


filters = mix[mix.index("static void S_MakeBlackmanWindowKernel"):mix.index("static filter_t	lowpass_l")]

source = r'''
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int qboolean;
#define true 1
#define false 0
#define q_min(a,b) ((a)<(b)?(a):(b))
#define RING 4096
typedef struct { int left, right; } portable_samplepair_t;
static portable_samplepair_t s_rawsamples[8192];
static struct { int channels, samples, samplepos, samplebits, signed8, speed; unsigned char *buffer; } device, *shm = &device;
static int sound_started = 1, snd_blocked, paintedtime, locked, cut, forgot, paused;
static void SNDDMA_LockBuffer(void) { assert(!locked++); }
static void SNDDMA_Submit(void) { assert(!--locked); }
static void SNDDMA_BlockSound(void) { paused = 1; }
static void SNDDMA_UnblockSound(void) { paused = 0; }
static void S_CutMusic(void) { assert(locked); cut++; }
static void S_ForgetMixOutput(void);
static void S_ClearFilteredLevels(void) {}
static struct { float value; } snd_filterquality = {5};
static struct { float accum[2]; } underwater = {{1, 1}};
static float hunk[8192];
#define Hunk_LowMark() 0
#define Hunk_AllocNoFill(size) (assert((size_t)(size) <= sizeof(hunk)), hunk)
#define Hunk_FreeToLowMark(mark) (void)(mark)
#define Sys_Error(...) abort()
static void S_ForgetMusicOutput(void) { assert(locked); forgot++; }
''' + filters + "static filter_t lowpass_l, lowpass_r;\n" + function(mix, "void S_ForgetMixOutput (void)") + function(dma, "static void S_SilenceBuffer (qboolean fade)") + function(dma, "void S_ClearBuffer (void)") \
    + function(dma, "qboolean S_BlockSound (void)") + function(dma, "void S_UnblockSound (void)") + r'''
static int get(int i) {     /* sample i from the play position, as signed 16 bit */
    i = (shm->samplepos + i) & (RING - 1);
    if (shm->samplebits == 16) return ((short *)shm->buffer)[i];
    if (shm->signed8) return ((signed char *)shm->buffer)[i] * 256;
    return (shm->buffer[i] - 128) * 256;
}
static void fill(int value) {
    for (int i = 0; i < RING; i++) {
        int v = (i & 1) ? -value : value;       /* left and right apart */
        if (shm->samplebits == 16) ((short *)shm->buffer)[i] = v;
        else shm->buffer[i] = v / 256 + (shm->signed8 ? 0 : 128);
    }
}
int main(void) {
    const struct { int bits, s8; } formats[] = {{16, 0}, {8, 0}, {8, 1}};
    const int fade = 44100 / 200 * 2;
    shm->channels = 2; shm->samples = RING; shm->speed = 44100;
    for (int f = 0; f < 3; f++) {
        shm->samplebits = formats[f].bits; shm->signed8 = formats[f].s8;
        shm->buffer = malloc(RING * shm->samplebits / 8);   /* exact, for the sanitizer */
        const int tick = 32000 / (fade / 2) + 2 * (shm->samplebits == 8 ? 256 : 1);
        for (int pos = 0; pos < RING; pos += 2) for (int m = 0; m < 5; m++) {
            const int mixed = (int[]){1000, fade / 2, 60, 1, 0}[m];     /* frames */
            const int len = mixed ? q_min(fade, mixed * 2) : fade;
            /* 0x3fffffff is the largest paintedtime S_Update_ lets by */
            shm->samplepos = pos;
            paintedtime = (m & 1 ? 0x3ffff000 : 0x10000) + pos / 2 + mixed;
            fill(32000); cut = forgot = 0;
            s_rawsamples[5].left = 1;
            S_ClearBuffer();
            assert(cut == 1 && forgot == 1 && !locked && !s_rawsamples[5].left);
            if (len == fade) assert(abs(get(0) - get(RING)) < 1 && get(0) > 31000);
            for (int i = 0; i < RING; i++) {
                int v = (i & 1) ? -get(i) : get(i);
                assert(v >= 0);
                if (i >= len) assert(v == 0);
                else if (len == fade && i >= 2) assert(v <= ((i & 1) ? -get(i - 2) : get(i - 2)) && ((i & 1) ? -get(i - 2) : get(i - 2)) - v <= tick);
            }
            int before = get(0);
            S_ClearBuffer();        /* loading a map clears more than once */
            assert(abs(get(0) - before) <= (len == fade ? tick : before));
            fill(32000); snd_blocked = 0;
            assert(S_BlockSound() && paused);
            for (int i = 0; i < RING; i++) assert(get(i) == 0);
            fill(32000); S_UnblockSound(); assert(!paused);
            for (int i = 0; i < RING; i++) assert(get(i) == 0);
        }
        free(shm->buffer);
    }
    /* A loud sound goes through the filters, then the buffer is cleared. */
    static int data[2048]; short ring[RING];
    shm->buffer = (unsigned char *)ring; shm->samplebits = 16;
    for (int clear = 0; clear < 2; clear++) {
        int loudest = 0;
        for (int i = 0; i < 2048; i++) data[i] = 4000000;
        S_LowpassFilter(data, 2, 1024, &lowpass_l); S_LowpassFilter(data + 1, 2, 1024, &lowpass_r);
        if (clear) S_ClearBuffer();
        memset(data, 0, sizeof(data));
        S_LowpassFilter(data, 2, 1024, &lowpass_l); S_LowpassFilter(data + 1, 2, 1024, &lowpass_r);
        for (int i = 0; i < 2048; i++) loudest = abs(data[i]) > loudest ? abs(data[i]) : loudest;
        assert(clear ? !loudest : loudest > 1000000);
    }
    assert(!underwater.accum[0] && !underwater.accum[1]);
    shm->buffer = NULL; S_ClearBuffer(); assert(!locked);
    puts("PASS: clearing the sound buffer fades out in 5 ms, and blocking it is immediate");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="sound-buffer-fade-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(source)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    subprocess.run(compiler + ["-std=gnu11", "-O1", "-Wall", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", "-g", str(path / "test.c"), "-lm", "-o",
                   str(path / "test")], check=True)
    environment = os.environ.copy()
    environment.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    subprocess.run([str(path / "test")], check=True, env=environment)
