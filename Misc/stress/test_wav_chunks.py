"""Run the engine's real WAV chunk parser on short and malformed files under ASan/UBSan.

Optionally pass another snd_mem.c to test instead. Requires a C compiler.
"""
from pathlib import Path
import os
import re
import shlex
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
path = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'Quake/snd_mem.c'
text = path.read_text(encoding='utf-8', errors='replace')
parser = text[text.index('#define WAV_FORMAT_EXTENSIBLE'):]
fields = re.search(r'typedef struct\s*\{[^}]*\bdataofs;[^}]*\}\s*wavinfo_t;',
                   (ROOT / 'Quake/q_sound.h').read_text(encoding='utf-8', errors='replace')).group(0)
source = r'''
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char byte;
typedef long long qofs_t;
#define WAV_FORMAT_PCM 1
#define Con_Printf(...) ((void)0)
#define Con_DPrintf2(...) ((void)0)
#define Con_Warning(...) ((void)0)
#define Sys_Error(...) exit(3)
''' + fields + '\n' + parser + r'''
int main(int argc, char **argv) {
 FILE *f=fopen(argv[1],"rb");fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
 byte *wav=malloc(n?n:1);if(fread(wav,1,n,f)!=(size_t)n)return 2;fclose(f); /* exact size: ASan sees any over-read */
 wavinfo_t info=GetWavinfo("test",wav,n);
 printf("%d %d %d\n",info.channels,info.loopstart,info.samples);free(wav);return 0;
}
'''


def chunk(name, data):
    return name + struct.pack('<I', len(data)) + data + b'\0' * (len(data) & 1)


def cue(start):
    return chunk(b'cue ', struct.pack('<IIi4sIIi', 1, 1, 0, b'data', 0, 0, start))


def mark(length):
    return chunk(b'LIST', b'adtl' + b'ltxt' + struct.pack('<IIi4s', 20, 1, length, b'mark') + b'\0' * 8)


def riff(*chunks):
    return chunk(b'RIFF', b'WAVE' + b''.join(chunks))


fmt = chunk(b'fmt ', struct.pack('<HHIIHH', 1, 1, 11025, 11025, 1, 8))
data = chunk(b'data', b'\x80' * 100)
INT_MAX = 2**31 - 1
# expected: channels, loopstart, samples
cases = {
    'no cue': (riff(fmt, data), (1, -1, 100)),
    'loop': (riff(fmt, cue(10), data), (1, 10, 100)),
    'loop from zero': (riff(fmt, cue(0), data), (1, 0, 100)),
    'loop with mark': (riff(fmt, cue(10), mark(50), data), (1, 10, 60)),
    'mark after data': (riff(fmt, data, cue(10), mark(50)), (1, 10, 60)),
    'loop past end': (riff(fmt, cue(100), data), (1, -1, 100)),
    'negative loop start': (riff(fmt, cue(-5), data), (1, -1, 100)),
    'negative loop start with mark': (riff(fmt, cue(-5), mark(50), data), (1, -1, 100)),
    'zero mark length': (riff(fmt, cue(10), mark(0), data), (1, 10, 100)),
    'negative mark length': (riff(fmt, cue(10), mark(-5), data), (1, 10, 100)),
    'overflowing mark length': (riff(fmt, cue(10), mark(INT_MAX), data), (1, 10, 100)),
    'mark length past end': (riff(fmt, cue(10), mark(5000), data), (1, 10, 100)),
    'loop start and mark past end': (riff(fmt, cue(100), mark(50), data), (1, -1, 100)),
    'no data': (riff(fmt), (0, 0, 0)),
    'loop with mark but no data': (riff(fmt, cue(10), mark(50000)), (0, 0, 0)),
    'empty cue': (riff(fmt, data, chunk(b'cue ', b'')), (1, -1, 100)),
    'cue without points': (riff(fmt, data, chunk(b'cue ', b'\0' * 4)), (1, -1, 100)),
    'cue one byte short': (riff(fmt, data, cue(10)[:4] + struct.pack('<I', 27) + cue(10)[8:35]), (1, -1, 100)),
    'short cue then mark': (riff(fmt, chunk(b'cue ', b'\0' * 4), mark(50), data), (1, -1, 100)),
    'one-byte RIFF': (b'RIFF' + struct.pack('<I', 1) + b'W', (0, 0, 0)),
}
failures = []
with tempfile.TemporaryDirectory(prefix='qssm-wav-') as temporary:
    work = Path(temporary)
    (work / 'test.c').write_text(source)
    compiler = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*compiler, '-std=gnu11', '-g', '-O1', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', 'test.c', '-o', 'test'], cwd=work, check=True)
    for name, (wav, expected) in cases.items():
        (work / 'test.wav').write_bytes(wav)
        run = subprocess.run([str(work / 'test'), str(work / 'test.wav')], capture_output=True, text=True)
        result = tuple(map(int, run.stdout.split())) if run.returncode == 0 else next(
            (line for line in run.stderr.splitlines() if 'ERROR' in line or 'runtime error' in line), run.returncode)
        if result != expected:
            failures.append(f'{name}: expected {expected}, got {result}')
if failures:
    sys.exit('FAIL:\n' + '\n'.join(failures))
print(f'PASS: {len(cases)} WAV chunk cases')
