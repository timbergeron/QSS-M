"""Compile the real music path: no clicks where music starts, stops, jumps or changes volume.

Drives S_RawSamples and S_PaintMusic the way BGM_Update and S_Update do, with
odd block sizes, and checks the painted output sample by sample. No audio
device or game data required.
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


state = mix[mix.index("#define	MUSIC_STEP_TIME"):mix.index("/* The output has gone silent")]

source = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int qboolean;
typedef unsigned char byte;
#define true 1
#define false 0
#define q_min(a,b) ((a)<(b)?(a):(b))
#define q_max(a,b) ((a)>(b)?(a):(b))
#define CLAMP(a,x,b) q_min(q_max(a,x),b)
#define PAINTBUFFER_SIZE 2048
#define MAX_RAW_SAMPLES 8192
typedef struct { int left, right; } portable_samplepair_t;
static struct { int speed; } device = {44100}, *shm = &device;
static struct { float value; } bgmvolume = {1};
static portable_samplepair_t paintbuffer[PAINTBUFFER_SIZE], s_rawsamples[MAX_RAW_SAMPLES];
static int s_rawend, paintedtime;
''' + state + function(mix, "static void S_PaintMusic (int count, float fade_step)") \
    + function(dma, "static inline int S_RawSample (const byte *data, int width, int index)") \
    + function(dma, "void S_RawSamples (int samples, int rate, int width, int channels, byte *data, float volume)") + r'''
#define FULL (32768.0 * 128)            /* full scale music after its 6 dB cut */
static double previous[2], largest;
static int rate = 44100, played;        /* source frames since the track began */
static double hertz = 200;
static float stream_volume = 1;

static void feed(int frames) {          /* a cosine: it starts at its peak */
    static short data[2 * MAX_RAW_SAMPLES * 5];
    for (int i = 0; i < frames; i++, played++) {
        data[2 * i] = (short)lrint(32000 * cos(2 * M_PI * hertz * played / rate));
        data[2 * i + 1] = -data[2 * i];
    }
    S_RawSamples(frames, rate, 2, 2, (byte *)data, stream_volume);
}
static void paint(int frames) {
    while (frames > 0) {
        int n = q_min(frames, 1 + rand() % 700);
        memset(paintbuffer, 0, sizeof(paintbuffer));
        S_PaintMusic(n, 1.0f / (shm->speed / 20));
        for (int i = 0; i < n; i++) {
            double now[2] = {paintbuffer[i].left / FULL, paintbuffer[i].right / FULL};
            for (int c = 0; c < 2; c++) {
                largest = fmax(largest, fabs(now[c] - previous[c]));
                previous[c] = now[c];
            }
            assert(fabs(now[0] + now[1]) < 1e-3);   /* the channels stay apart */
        }
        paintedtime += n;
        frames -= n;
    }
}
static void fill(void) {
    if (s_rawend < paintedtime) s_rawend = paintedtime;
    int n = (int)((long long)(paintedtime + MAX_RAW_SAMPLES - s_rawend) * rate / shm->speed);
    if (n > 0) feed(n);
}
static void run(int frames) { while (frames > 0) { fill(); paint(q_min(frames, 735)); frames -= 735; } }
static void smooth(const char *what, double limit) {
    if (largest > limit) { printf("%s: jump of %.4f\n", what, largest); exit(1); }
    largest = 0;
}
static void quiet(void) { assert(previous[0] == 0 && previous[1] == 0 && !snd_music.step[0] && !snd_music.step[1]); }

int main(void) {
    const int speeds[] = {11025, 44100, 48000}, rates[] = {22050, 44100, 48000};
    for (int s = 0; s < 3; s++) for (int r = 0; r < 3; r++) {
        shm->speed = speeds[s]; rate = rates[r];
        /* What the music itself does, and what a full scale step may do in one
         * sample as it dies away over 5 ms. A click is a jump of up to 2. */
        const double wave = 2 * M_PI * 520 / shm->speed, limit = wave + 2.2 / (.005 * shm->speed);
        assert(limit < .4);
        s_rawend = 0; S_ForgetMusicOutput(); previous[0] = previous[1] = 0; largest = 0; paintedtime += 100000;
        bgmvolume.value = 1; stream_volume = 1; hertz = 200; played = 0;

        for (int k = 0; k < 40; k++) {  /* start, then stop or switch at any phase */
            run(shm->speed / 20 + rand() % 500);
            smooth("start or switch", limit);
            S_CutMusic(); played = 0; hertz = 200 + 40 * (k % 9);
            if (k & 1) { paint(shm->speed / 5); smooth("stop", limit); quiet(); }
        }
        run(shm->speed / 5); smooth("start", limit);
        for (int k = 0; k < 12; k++) {  /* the slider, thrown about */
            bgmvolume.value = (k & 1) ? rand() % 100 / 100.f : (k & 2) ? 1 : 0;
            run(shm->speed / 5);
            smooth("bgmvolume", wave + 1.0 / (shm->speed / 20) + 1e-3);
            if (!bgmvolume.value) quiet();
        }
        bgmvolume.value = 1; run(shm->speed / 5); largest = 0;
        stream_volume = 0; run(shm->speed); smooth("stream volume", limit); quiet();
        stream_volume = 1; run(shm->speed); smooth("stream volume", limit);
        paint(MAX_RAW_SAMPLES + shm->speed / 5); smooth("ran out", limit); quiet();
        played = 0; run(shm->speed / 5); smooth("back again", limit);

        /* The device ran dry or was cleared: from silence, not from the past. */
        S_CutMusic(); S_ForgetMusicOutput(); previous[0] = previous[1] = 0; largest = 0;
        paint(64); quiet(); smooth("after a clear", 1e-9);
        for (int k = 0; k < 2; k++) {   /* not a number, or out of range */
            bgmvolume.value = k ? NAN : -5; run(shm->speed / 5); quiet();
        }
        bgmvolume.value = 7; run(shm->speed / 5); assert(fabs(previous[0]) <= 1.01);
    }

    /* Untouched music comes out exactly as it went in, and all of it does. */
    shm->speed = rate = 44100; bgmvolume.value = 1; S_CutMusic(); S_ForgetMusicOutput();
    short data[2000]; for (int i = 0; i < 2000; i++) data[i] = i < 2 ? 0 : (short)(rand() - rand());
    s_rawend = paintedtime;
    S_RawSamples(1000, rate, 2, 2, (byte *)data, 1);
    memset(paintbuffer, 0, sizeof(paintbuffer));
    S_PaintMusic(1000, .001f);
    for (int i = 0; i < 1000; i++)
        assert(paintbuffer[i].left == data[2 * i] * 128 && paintbuffer[i].right == data[2 * i + 1] * 128);
    puts("PASS: music starts, stops, switches, runs out and changes volume without a click");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="music-transitions-") as directory:
    path = Path(directory)
    (path / "test.c").write_text(source)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    subprocess.run(compiler + ["-std=gnu11", "-O1", "-Wall", "-Wno-unused-function",
                   "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g",
                   str(path / "test.c"), "-lm", "-o", str(path / "test")], check=True)
    environment = os.environ.copy()
    environment.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    subprocess.run([str(path / "test")], check=True, env=environment)
