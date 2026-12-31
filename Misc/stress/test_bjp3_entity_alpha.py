"""Send BJP3 entity alpha from the real server code to the real client code.

The client only reads the alpha and fullbright floats when U_TRANS is set, gets
no alpha with a BJP3 baseline, and takes an alpha of 0 to mean the default.

Run: python3 Misc/stress/test_bjp3_entity_alpha.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
server = (ROOT / "Quake/sv_main.c").read_text()
client = (ROOT / "Quake/cl_parse.c").read_text()


def block(text, start, end, after=0):
    start = text.index(start, after)
    return text[start:text.index(end, start)]


writer = server.index("void SV_WriteEntitiesToClient (client_t *client, sizebuf_t *msg)\n{")
bits = block(server, "\t\t//spike -- PROTOCOL_VERSION_BJP3", "\t\telse\n", writer)
write = block(server, "\t\t//spike -- nehahra protocols are awkward",
              "\t\telse\n", server.index("if (bits & U_ANGLE3)\n\t\t\tMSG_Write", writer))
read = block(client, "\t\t//HACK: if this bit is set, assume this is PROTOCOL_NEHAHRA", "\n\t}\n\telse\n")

source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

server_t sv;
client_state_t cl;
static qboolean warn_about_nehahra_protocol;
static float message[8];
static int written, readcount;

void MSG_WriteFloat(sizebuf_t *msg, float f) { message[written++] = f; }
float MSG_ReadFloat(void) { return message[readcount++]; }
void Con_Warning(const char *format, ...) { }

static unsigned int write_entity(edict_t *ent) {
    sizebuf_t *msg = NULL;
    unsigned int bits = 0;
'''
source += bits + write
source += r'''
    return bits;
}

static void read_entity(entity_t *ent, unsigned int bits) {
'''
source += read
source += r'''
}

int main(void) {
    static edict_t server_ent;
    static entity_t client_ent;
    sv.protocol = cl.protocol = PROTOCOL_VERSION_BJP3;

    /* The client's baseline alpha is always the default here. */
    for (int baseline = 0; baseline < 256; baseline++)
    for (int alpha = 0; alpha < 256; alpha++)
    for (int fullbright = 0; fullbright < 2; fullbright++) {
        written = readcount = 0;
        server_ent.baseline.alpha = baseline;
        server_ent.alpha = alpha;
        server_ent.v.effects = fullbright ? EF_FULLBRIGHT : 0;
        client_ent.alpha = 77;
        client_ent.effects = 0;
        read_entity(&client_ent, write_entity(&server_ent));
        assert(written == readcount && "client lost its place in the message");
        assert(!!(client_ent.effects & EF_FULLBRIGHT) == fullbright);
        if (fullbright && alpha == ENTALPHA_DEFAULT)
            assert(client_ent.alpha == ENTALPHA_ONE);
        else
            assert(client_ent.alpha == alpha);
    }
    puts("PASS: BJP3 entities keep their alpha and fullbright");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-bjp3-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    binary = work / "test"
    cc = shlex.split(os.environ.get("CC", "cc"))
    includes = [f"-I{ROOT / path}" for path in ("Quake", "Windows/SDL3/include")]
    subprocess.run([*cc, "-std=gnu11", "-O1", "-g", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *includes,
                    str(work / "test.c"), "-lm", "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
