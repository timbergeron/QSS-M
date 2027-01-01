"""Check gl_load24bit_strict with an id1 texture pack and a mod that has its own map.

Usage: python3 Misc/stress/test_live_texture_strict.py [binary] [id1-assets] [--driver offscreen]
Requires original pak0/pak1 files. Artifacts stay in .codex-build/live-textures.
id1's replacements are 64x64 and the mod's own are 32x32, so imagelist shows
which game directory an image came from.
"""
from pathlib import Path
import argparse
import os
import re
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / '.codex-build/live-textures'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('binary', nargs='?', type=Path, default=ROOT / 'Quake/quakespasm')
parser.add_argument('assets', nargs='?', type=Path, default=ROOT / '.codex-build/beachvolley-md3-verification/quake/id1')
parser.add_argument('--driver', help='SDL video driver, such as offscreen')
args = parser.parse_args()
BINARY, ASSETS = args.binary.resolve(), args.assets.resolve()
WORK.mkdir(parents=True, exist_ok=True)
run = Path(tempfile.mkdtemp(prefix='strict-', dir=WORK))
id1, mod = run / 'id1', run / 'strictmod'
id1.mkdir()
mod.mkdir()

files = {}
for n in ('pak0.pak', 'pak1.pak'):
    (id1 / n).symlink_to(ASSETS / n)
    data = (ASSETS / n).read_bytes()
    magic, offset, length = struct.unpack_from('<4sII', data)
    assert magic == b'PACK'
    for i in range(offset, offset + length, 64):
        name, start, size = struct.unpack_from('<56sII', data, i)
        files[name.split(b'\0')[0].decode()] = data[start:start + size]


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def tga(game, name, size=64):
    write(game / (name + '.tga'), struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, size, size, 32, 8)
          + bytes((240, 180, 20, 255)) * (size * size))


def png(game, name, size=32):
    chunk = lambda kind, body: struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))
    write(game / (name + '.png'), b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0))
          + chunk(b'IDAT', zlib.compress((b'\0' + bytes((20, 180, 240, 255)) * size) * size)) + chunk(b'IEND', b''))


def textures(bsp):
    offset, _ = struct.unpack_from('<II', bsp, 4 + 2 * 8)
    count, = struct.unpack_from('<I', bsp, offset)
    for i in range(count):
        relative, = struct.unpack_from('<i', bsp, offset + 4 + i * 4)
        if relative >= 0:
            yield bsp[offset + relative:offset + relative + 16].split(b'\0')[0].decode()


# id1 has a complete pack; the mod ships its own copies of a map, a gun, an
# explosion and a health box, and one picture for its map.
walls = set()
for name in ('maps/start.bsp', 'maps/b_bh25.bsp'):
    for texture in textures(files[name]):
        base = 'textures/' + texture.replace('*', '#')
        if texture.lower().startswith('sky'):
            tga(id1, base + '_back')
            tga(id1, base + '_front')
            continue
        tga(id1, base)
        if texture.startswith('*'):
            tga(id1, base + '_norm')
        else:
            tga(id1, base + '_glow')
            if name == 'maps/start.bsp':
                walls.add(texture)
own = sorted(w for w in walls if not w.startswith('+'))[0]
png(mod, 'textures/' + own)     # id1's .tga comes first in the search order
for name in ('progs/v_shot.mdl', 'progs/v_axe.mdl', 'progs/v_rock.mdl', 'progs/s_explod.spr'):
    tga(id1, name + '_0')
for name in ('progs/v_shot.mdl', 'progs/v_axe.mdl', 'progs/s_explod.spr', 'maps/b_bh25.bsp'):
    write(mod / name, files[name])
# The glow has its own size, so reloading it from the base skin would show.
write(mod / 'progs/v_nail.mdl', files['progs/v_nail.mdl'])
png(mod, 'progs/v_nail.mdl_0', 32)
png(mod, 'progs/v_nail.mdl_0_glow', 16)
# Chase view makes a recolored copy of the player's indexed skin. id1's .tga
# comes before the mod's .lmp in the search order.
write(mod / 'progs/player.mdl', files['progs/player.mdl'])
write(mod / 'progs/player.mdl_0.lmp', struct.pack('<II', 32, 32) + bytes([102]) * 1024)
tga(id1, 'progs/player.mdl_0')
write(mod / 'maps/modmap.bsp', files['maps/start.bsp'])
offset, length = struct.unpack_from('<II', files['maps/start.bsp'], 4)
entities = files['maps/start.bsp'][offset:offset + length].split(b'\0')[0].decode('latin-1')
spot = re.search(r'"classname"\s+"info_player_start"[^}]*?"origin"\s+"([^"]+)"|"origin"\s+"([^"]+)"[^}]*?"classname"\s+"info_player_start"', entities)
entities += '{\n"classname" "item_health"\n"origin" "%s"\n}\n' % (spot[1] or spot[2])   # start has no health box
write(mod / 'maps/modmap.ent', entities.encode('latin-1'))

wait = 'wait\n' * 12
spawn = wait + 'cmd pext\n' + wait * 8
show = lambda label: f'echo STRICT_{label}\nimagelist\n' + wait
config = ('sv_public 0\nsv_port_rtc ""\ncl_demoreel 0\ncl_web_download_url ""\ncl_web_download_url2 ""\n'
          'host_maxfps 144\nvid_vsync 0\ndeveloper 1\ngl_load24bit 1\nr_fastsky 0\nr_telestyle 2\n'
          'gl_load24bit_skins 1\ngl_load24bit_hud 0\ngl_nocolors 0\nr_replacemodels ""\nsv_cheats 1\ngl_load24bit_strict 0\n')
commands = (config + 'map modmap\n' + spawn + show('OFF')
            + 'gl_load24bit_strict 1\n' + wait + show('ON')
            + 'vid_unlock\nvid_width 336\nvid_restart\n' + wait * 2 + show('RESTART')
            + 'gl_load24bit_strict 0\n' + wait + show('OFF_AGAIN')
            + 'gl_load24bit_strict 1\nmap start\n' + spawn + show('ID1_MAP')
            + 'map modmap\n' + spawn + show('FRESH')
            + 'chase_active 1\n' + wait + show('CHASE')
            + 'vid_width 320\nvid_restart\n' + wait * 2 + show('CHASE_RESTART') + 'chase_active 0\n'
            # The weapon wheel draws its axe from the model's skin.
            + 'tex_verify 1\n+weaponwheel\n' + wait + 'echo WHEEL_STRICT\ngl_load24bit_strict 0\n' + wait
            + 'echo WHEEL_LOOSE\ngl_load24bit 0\n' + wait + 'echo WHEEL_ORIGINAL\n-weaponwheel\nquit\n')
(id1 / 'config.cfg').write_text(config)
(id1 / 'autoexec.cfg').write_text(commands)
env = {**os.environ, 'XDG_CACHE_HOME': str(run / 'cache')}
if args.driver:
    env.update(SDL_VIDEO_DRIVER=args.driver, LIBGL_ALWAYS_SOFTWARE='1')
logpath = run / 'engine.log'
print(f'Running strict texture checks: {run}', flush=True)
with logpath.open('w') as log:
    result = subprocess.run([str(BINARY), '-basedir', str(run), '-game', 'strictmod', '-nohome', '-window',
                             '-width', '320', '-height', '240', '-nosound', '-nojoy', '-nomouse', '-nolan',
                             '-noquakeimport'], cwd=run, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=90)
text = logpath.read_text(errors='replace')
assert result.returncode == 0, text[-4000:]
assert not re.search(r'TexMgr_FreeTexture: not found|invalid source|Host_Error|Sys_Error|Segmentation', text), text[-4000:]


def rows(label):
    chunk = re.split(rf'STRICT_{label}\s*\n', text, maxsplit=1)[1].split('STRICT_', 1)[0]
    return [(name.strip(), int(w)) for w, h, name in re.findall(r'^\s+(\d+) x\s*(\d+) (.+)$', chunk, re.M)]


def stage(label):
    images = rows(label)
    assert len(images) == len(dict(images)), f'duplicate textures at {label}'
    return dict(images)


def check(label, mapname, filtered):
    images = stage(label)
    world = {n: w for n, w in images.items() if n.startswith(f'textures/{mapname}/') or
             re.match(r'textures/(#|sky)', n)}
    liquids = [n for n in world if '#' in n and not n.endswith('_norm')]
    if filtered:
        assert world == {f'textures/{mapname}/{own}': 32}, (label, world)
    else:
        assert len(world) > 50 and set(world.values()) == {64}, (label, world)
        assert liquids, label
        assert any(n.endswith('_norm') for n in world), (label, 'teleporter normal map')
        assert any(n.endswith('_back') for n in world) and any(n.endswith('_glow') for n in world), label
    for name in ('progs/v_shot.mdl_0', 'progs/v_axe.mdl_0', 'progs/s_explod.spr_0'):     # the mod's copies
        assert (name not in images) == filtered, (label, name)
    assert images.get('progs/v_nail.mdl_0') == 32, (label, "the mod's own skin")
    assert images.get('progs/v_nail.mdl_0_glow') == 16, (label, "the mod's own glow")
    assert images.get('progs/v_rock.mdl_0') == 64, (label, "id1's own model lost its id1 skin")
    assert [n for n in images if n.startswith('textures/b_bh25/')], (label, 'health box replacement')
    return sorted(images.items())


off = check('OFF', 'modmap', False)
on = check('ON', 'modmap', True)
assert check('RESTART', 'modmap', True) == on, 'vid_restart changed the filtered images'
assert check('OFF_AGAIN', 'modmap', False) == off, 'turning it off did not restore the replacements'
id1map = stage('ID1_MAP')
world = {n: w for n, w in id1map.items() if n.startswith('textures/start/')}
assert len(world) > 50, 'id1 map lost its id1 replacements'
assert world.pop(f'textures/start/{own}') == 64 and set(world.values()) == {64}, world
check('FRESH', 'modmap', True)
for label in ('CHASE', 'CHASE_RESTART'):
    players = [w for name, w in rows(label) if name == 'progs/player.mdl_0']
    assert len(players) >= 2 and set(players) == {32}, (label, 'recolored player skin', players)


def wheel_axe(begin, end):
    chunk = text.split(begin, 1)[1].split(end, 1)[0]
    hashes = re.findall(r'^texhash weaponwheel_axe 0 (.+)$', chunk, re.M)
    assert len(hashes) == 1, (begin, hashes)
    return hashes[0]


strict, loose, original = (wheel_axe(*pair) for pair in
                           [('STRICT_CHASE_RESTART', 'WHEEL_STRICT'), ('WHEEL_STRICT', 'WHEEL_LOOSE'), ('WHEEL_LOOSE', 'WHEEL_ORIGINAL')])
assert strict == original and loose != original, 'weapon wheel axe used the wrong skin'
print('PASS: live toggling, video restart, map changes, world, liquid, sky, glow and teleporter images, '
      'alias skins and glows, recolored players, the weapon wheel axe, sprites, id1 maps and models under a mod, and item boxes')
