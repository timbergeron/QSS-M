#!/usr/bin/env python3
"""Render Rogue MDL and id1 MD5 skins from the same precache slot.

Requires SDL3 with offscreen OpenGL and the original registered id1 PAKs.
Run with --bin Quake/quakespasm --paks /path/to/id1.
"""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
import alias_visual_probe as visual
import qssm_stress as stress
import test_viewmodel_opacity as models

ROOT = Path(__file__).resolve().parents[2]
MODEL_NAME = 'progs/rogue_skin_fixture.mdl'


def build_demo(swap):
    def frame(message):
        return struct.pack('<Ifff', len(message), 0, 90, 0) + message

    def baseline(entity, skin, origin):
        return (struct.pack('<BHBBBB', 22, entity, 2, 0, 0, skin)
                + b''.join(struct.pack('<hB', coord * 8, angle)
                           for coord, angle in zip(origin, (0, 64, 0))))

    serverinfo = (struct.pack('<BIBB', 11, 15, 1, 0)
                  + b'Rogue skin fixture\0maps/start.bsp\0'
                  + MODEL_NAME.encode() + b'\0\0\0')
    demo = bytearray(b'-1\n')
    demo += frame(serverinfo + b'\x05\x01\x00\x19\x01')  # setview and signon 1
    demo += frame(baseline(1, 0, (544, 288, 32)) + baseline(2, 0, (567, 382, 36))
                  + baseline(3, 1, (521, 382, 36)) + b'\x19\x02')
    demo += frame(b'\x19\x03')
    for tick in range(1, 150):
        clientdata = struct.pack('<BfBHIh6B', 7, tick * .05, 15, 1024, 0, 100, *([0] * 6))
        update = b'\x80\x01\x80\x02\x80\x03'
        if swap and tick > 12:
            update = b'\x80\x01\x81\x10\x02\x01\x81\x10\x03\x00'  # U_SKIN
        demo += frame(clientdata + update)
    return demo + frame(b'\x02')  # disconnect


def tga(rgb):
    header = struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, 16, 16, 24, 0)
    return header + bytes(rgb[::-1]) * 256


def build_mdl():
    mdl = bytearray(models.make_mdl(1))
    struct.pack_into('<i', mdl, 48, 2)  # numskins
    skin = struct.pack('<i', 0) + bytes([0]) + bytes([208]) * 255  # single blue skin
    mdl[84:344] = skin * 2
    return mdl


def prepare(base, paks, case):
    for directory in ('id1/progs', 'rogue', 'fixture_mod/progs'):
        (base / directory).mkdir(parents=True)
    for pak in paks:
        (base / 'id1' / pak.name).symlink_to(pak)
    (base / 'quakespasm.pak').symlink_to(ROOT / 'Quake/quakespasm.pak')

    mdl = build_mdl()
    header = struct.pack('<4sII', b'PACK', 12 + len(mdl), 64)
    directory = struct.pack('<56sII', MODEL_NAME.encode(), 12, len(mdl))
    (base / 'rogue/pak0.pak').write_bytes(header + mdl + directory)
    mesh_path = Path(MODEL_NAME).with_suffix('.md5mesh')
    md5 = models.make_md5(1)
    (base / 'id1' / mesh_path).write_bytes(md5)
    (base / 'id1/progs/opacity_00_00.tga').write_bytes(tga((255, 0, 240)))

    game = base / 'rogue'
    if case == 'higher-mdl':
        game = base / 'fixture_mod'
        (game / MODEL_NAME).write_bytes(mdl)
    if case == 'higher-md5':
        game = base / 'fixture_mod'
        (game / mesh_path).write_bytes(md5.replace(b'opacity', b'fixture_green'))
        (game / 'progs/fixture_green_00_00.tga').write_bytes(tga((0, 255, 10)))
    (game / 'fixture.dem').write_bytes(build_demo(case == 'skin-swap'))
    return game


def render_case(engine, base, paks, case):
    game = prepare(base, paks, case)
    replacements = '' if case == 'disabled' else 'md5mesh'
    config = [f'r_replacemodels "{replacements}"', 'host_maxfps 72', 'vid_vsync 0',
              'r_drawworld 0', 'gl_clear 1', 'r_clearcolor 2', 'r_fullbright 1', 'r_outline 0',
              'r_particles 0', 'r_shadows 0', 'r_dynamic 0', 'crosshair 0', 'con_notifytime 0',
              'scr_showfps 0', 'scr_demobar_timeout -1', 'r_drawviewmodel 0', 'viewsize 120',
              'playdemo fixture'] + ['wait'] * 72
    if case == 'video-restart':
        config += ['vid_unlock', 'vid_restart'] + ['wait'] * 10
    if case in ('live-disable', 'live-toggle-client-arrays'):
        config += ['r_replacemodels ""'] + ['wait'] * 10
    if case == 'live-toggle-client-arrays':
        config += ['r_replacemodels md5mesh'] + ['wait'] * 10
    if case == 'gamedir-reload':
        config += ['game id1', 'wait', 'game rogue', 'wait',
                   'r_replacemodels md5mesh', 'playdemo fixture'] + ['wait'] * 72
    config += ['screenshot tga 90'] + ['wait'] * 16 + ['quit']
    (game / 'fixture.cfg').write_text('\n'.join(config) + '\n')

    args = [str(engine), '-basedir', str(base), '-rogue', '-nosound', '-window',
            '-width', '320', '-height', '240']
    if game.name != 'rogue':
        args += ['-game', game.name]
    if case in ('client-arrays', 'live-toggle-client-arrays'):
        args += ['-novbo']
    args += ['+exec', 'fixture.cfg']
    result = subprocess.run(args, timeout=45, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=dict(os.environ, SDL_VIDEO_DRIVER='offscreen', SDL_AUDIO_DRIVER='dummy',
                                     LP_NUM_THREADS='2', MESA_SHADER_CACHE_DISABLE='1'))
    log = result.stdout.decode(errors='replace')
    shots = list((game / 'screenshots').glob('*.tga'))
    assert result.returncode == 0 and len(shots) == 1 and 'Host_Error:' not in log, log
    return visual.read_tga(shots[0])


def colors_by_half(image):
    width, height, pixels = image['width'], image['height'], image['pixels']
    counts = [{'blue': 0, 'magenta': 0, 'green': 0} for _ in range(2)]
    for y in range(height):
        for x in range(width):
            offset = (y * width + x) * 3
            r, g, b = pixels[offset:offset + 3]
            half = counts[x >= width // 2]
            if r > 90 and b > 90 and g < 30:
                half['magenta'] += 1
            if g > 150 and r < 30 and b < 30:
                half['green'] += 1
            if b > 150 and g < 30 and r < 30:
                half['blue'] += 1
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bin', type=Path, required=True)
    parser.add_argument('--paks', required=True)
    args = parser.parse_args()
    models.CHASE_FIXTURE = True
    paks = stress.find_paks(args.paks)
    cases = {
        'shared-and-rogue-only': ('blue', 'magenta'),
        'skin-swap': ('magenta', 'blue'),
        'video-restart': ('blue', 'magenta'),
        'client-arrays': ('blue', 'magenta'),
        'disabled': ('blue', 'blue'),
        'live-disable': ('blue', 'blue'),
        'live-toggle-client-arrays': ('blue', 'magenta'),
        'gamedir-reload': ('blue', 'magenta'),
        'higher-mdl': ('blue', 'blue'),
        'higher-md5': ('green', 'green'),
    }
    with tempfile.TemporaryDirectory(prefix='qssm-rogue-skins-') as temp:
        for case, expected in cases.items():
            image = render_case(args.bin.resolve(), Path(temp) / case, paks, case)
            counts = colors_by_half(image)
            for half, color in zip(counts, expected):
                assert half[color] > 100 and all(count == 0 for name, count in half.items() if name != color), (
                    case, expected, counts)
            print(f'PASS: {case}', flush=True)


if __name__ == '__main__':
    main()
