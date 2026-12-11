"""Exercise cfg_convert and exec with registered Quake data in an isolated basedir.

Run: python Misc/stress/test_cfg_convert.py <engine> --paks <id1 directory>
On Windows, pass the repository's Visual Studio x64 Release executable.
"""

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile


def run_engine(engine, base, script):
    (base / "id1" / "quake.rc").write_text(script, encoding="ascii")
    log = engine.parent / "qconsole.log" if os.name == "nt" else base / "qconsole.log"
    log_start = log.stat().st_size if log.exists() else 0
    result = subprocess.run(
        [str(engine), "-basedir", str(base), "-noquakeimport", "-condebug",
         "-window", "-width", "640", "-height", "480", "-nosound"],
        cwd=base, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=35,
    )
    output = result.stdout.decode("ascii", errors="replace")
    if log.exists():
        with log.open("rb") as stream:
            stream.seek(log_start if log.stat().st_size >= log_start else 0)
            output += stream.read().decode("ascii", errors="replace")
    assert result.returncode == 0 and "CFG_CONVERT_DONE" in output, output[-5000:]
    return output


def check_shareware(engine, paks, base):
    game = base / "id1"
    game.mkdir(parents=True)
    shutil.copyfile(paks / "pak0.pak", game / "pak0.pak")
    (game / "shareware.cfg").write_text('fov "106"\n', encoding="ascii")
    output = run_engine(engine, base,
        'cfg_convert shareware.cfg ezquake\nexec shareware_ezquake.cfg\n'
        'fov\necho CFG_CONVERT_DONE\nquit\n')
    assert '"fov" is "106"' in output, "Shareware could not exec the converted config\n" + output[-2000:]


def run(engine, paks):
    if os.name == "nt":
        approved = (Path(__file__).resolve().parents[2] / "Windows/VisualStudio/"
                    "Build-quakespasm/x64/Release/quakespasm.exe")
        if engine != approved:
            raise ValueError(f"Use the approved Windows engine path: {approved}")

    with tempfile.TemporaryDirectory(prefix="qssm-cfg-convert-") as directory:
        base = Path(directory) / "registered"
        game = base / "id1"
        configs = game / "configs"
        configs.mkdir(parents=True)
        for name in ("pak0.pak", "pak1.pak"):
            shutil.copyfile(paks / name, game / name)
        packed = b'echo CFG_PACKED_WRONG_FILE\n'
        (game / "pak2.pak").write_bytes(
            struct.pack("<4sii", b"PACK", 12 + len(packed), 64) + packed +
            struct.pack("<56sii", b"configs/ezfixture_ezquake.cfg", 12, len(packed)))

        qrack = ('cl_maxfps "144"\ngl_interpolate_animation "0"\n_cl_color "69"\n'
                 'host_maxfps "72"\ngl_conalpha "0.4"\nsnd_khz "48"\n')
        original = configs / "qrack notes.cfg"
        original.write_text(qrack, encoding="ascii")
        qrack_default = base / "qrack" / "config.cfg"
        qrack_default.parent.mkdir()
        qrack_default.write_bytes(b'cl_maxfps "165"\rgl_interpolate_transform "0"\r')
        (game / "binary.cfg").write_bytes(b'fov "80"\0fov "90"\n')
        ezquake = game / "ezfixture.cfg"
        ezquake.write_bytes((
            '\ufeff// ezQuake config\r\n'
            'unbindall\r\nunaliasall\r\n'
            'seta\ts_khz "22"\r\n'
            'crosshair "4"\r\n'
            'crosshaircolor "1 0 0"\r\n'
            'v_damagecshift "not-a-number"\r\n'
            'sys_ticrate "0.2"\r\n'
            'gl_contrast "2"\r\ngl_gamma "0.5"\r\n'
            'cl_clock "2"\r\ngl_outline "2"\r\ngl_outline "1e20"\r\n'
            'bind k "toggle crosshairalpha"\r\nbind l "cycle crosshair 0 1"\r\nbind m "toggle no_such_setting"\r\n'
            'bind n "reset crosshair"\r\nbind i "if volume < 2 then echo bare"\r\n'
            'alias cfg_if_test "if $volume >= 0 then echo CFG_IF_RAN"\r\nscr_conback "2"\r\ngl_turbalpha "0.5"\r\ngl_caustics "1"\r\n'
            'password "fixture-placeholder"\r\n'
            'bind MOUSE2 "password fixture-placeholder"\r\n'
            '/* source note\r\nfov 60\r\n*/\r\n'
            'alias later "echo CFG_ALIAS_RAN; foreign_command hi"\r\n'
            'alias supported_chain "unsupported_alias; forward_alias"\r\n'
            'alias unsupported_alias "foreign_command bye"\r\n'
            'alias forward_alias "echo CFG_FORWARD_RAN"\r\n'
            'bind LCTRL "foreign_command"\r\n'
            'bind RCTRL "say gg :) (good game)"\r\n'
            'alias converted_rate "cl_maxfps 120; echo CFG_RATE_RAN"\r\n'
            'echo "' + 'x' * 1100 + '"\r\n'
            'fov "111"'
        ).encode("utf-8"))
        # FTE with the ezhud plugin also saves hud_ settings, so detection
        # must still pick FTE from its own names
        fte = game / "fte.cfg"
        fte.write_text(
            '// Quake config file\n'
            'bind , ""\n'
            'bind "LALT" "echo CFG_LALT_FIRST"\n'
            'bind "LALT" "echo CFG_LALT_SECOND"\n'
            'bind "RALT" "echo CFG_RALT"\n'
            'unbind RALT\n'
            'bind j "echo CFG_UNCLOSED_RAN\n'
            'seta cfg_save_name "fte"\n'
            'seta r_particlesystem "script"\n'
            'seta gl_texturemode2d "l"\n'
            'hud_fps_show "1"\nhud_clock_show "1"\nhud_speed_show "1"\nhud_gun_show "0"\nhud_net_show "0"\n'
            'seta gl_texturemode "nll"\t//Specifies how world/model textures appear.\n'
            'crosshair "3"\n'
            'crosshairsize "12"\n'
            'r_fastskycolour "0"\n'
            's_khz "44100"\t//Values above 1000 are explicitly in hertz.\n'
            'cl_run "1"\n'
            'bind o "if volume < 0 then volume = 0"\nbind p "if crosshairalpha > 0.5 then echo hi"\n'
            'bind u "if volume < 0 then echo a else echo b"\n'
            'bind y "if volume > 0 && crosshairalpha < 1 then echo z"\nbind g "if volume =~ x then echo r"\n'
            'spectator "fixture-spectator"\n'
            'qtv_password "fixture-qtv"\n'
            'setinfo password fixture-setinfo\n'
            'bind q "say hi; setinfo password fixture-nested"\n'
            'bind r "if (1) then password fixture-if"\n'
            'seta cfg_save_aliases "0"\n'
            'r_texturemode "GL_BOGUS"\n'
            'bind W "echo CFG_UPPER_W"\n'
            'bind GP_LSHOULDER "echo CFG_PAD_LB"\nbind GP_RTRIGGER "echo CFG_PAD_RT"\nbind GP_START "echo no"\n'
            'alias +cfgzoom "fov 30"\nalias -cfgzoom "foreign_command"\nbind z "+cfgzoom"\n'
            'alias +cfgok "echo CFG_OK_DOWN"\nalias -cfgok "echo CFG_OK_UP"\n'
            'alias cfg_commented "echo CFG_LIVE // ; echo CFG_COMMENTED_RAN"\n'
            'cl_maxfps "200"\n'
            'seta gamma "2"\nseta contrast "1.5"\ncl_backspeed ""\ncl_forwardspeed "400"\n'
            'r_renderscale "0.5"\nvid_width "0"\nr_nolerp "1"\ngl_maxdist "0"\n'
            'seta com_protocolname "FTE-Quake DarkPlaces-Quake"\n'
            'net_master1 ""\nseta r_nolerp_list ""\nr_skybox ""\npm_stepheight ""\nsaved1 "0"\n',
            encoding="ascii")
        (game / "mixed.cfg").write_text(
            'seta cfg_save_name "fte"\nhud_fps_show "1"\ncrosshair "2"\ncrosshairsize "8"\n'
            'crosshaircolor "255 0 0"\n', encoding="ascii")
        (game / "short.cfg").write_text('s_khz "44"\ncrosshair "3"\n', encoding="ascii")
        (game / "fte2.cfg").write_text(
            'seta cfg_save_name "fte"\nseta r_particlesystem "script"\nseta gl_texturemode2d "l"\n'
            'gl_texturemode "ln"\ngamma "1.3"\nseta v_gammainverted "1"\n', encoding="ascii")
        (game / "fte3.cfg").write_text(
            'seta cfg_save_name "fte"\nseta r_particlesystem "script"\nseta gl_texturemode2d "l"\n'
            'gamma = 2\ncontrast = 1.5\ncl_backspeed ""\ncl_forwardspeed = 400\n', encoding="ascii")
        output = run_engine(engine, base,
            'cfg_convert "configs/qrack notes.cfg" qrack\n'
            'cfg_convert "configs/qrack notes.cfg" qrack\n'
            'cfg_convert qrack\n'
            'cfg_convert binary.cfg\n'
            'cfg_convert ezfixture.cfg\n'
            'exec "configs/qrack notes_2.cfg"\n'
            'host_maxfps\ntopcolor\nbottomcolor\n'
            'exec configs/config_qrack.cfg\n'
            'host_maxfps\nr_lerpmove\n'
            'bind MOUSE4 "echo keep this binding"\nalias keep_alias "echo CFG_EXISTING_ALIAS"\n'
            'exec configs/ezfixture_ezquake_2.cfg\n'
            'later\nsupported_chain\nconverted_rate\nhost_maxfps\nfov\nbind CTRL\nsnd_mixspeed\ncrosshair\n'
            'bind MOUSE4\nkeep_alias\n'
            'cfg_convert fte.cfg\ncfg_convert fte\n'
            'bind , "echo CFG_COMMA_OLD"\nbind ALT "echo CFG_ALT_OLD"\n'
            'r_fastskycolor 0x123456\ncl_alwaysrun 0\n'
            'exec configs/fte.cfg\n'
            'bind ,\nbind ALT\nbind j\ngl_texturemode\nscr_crosshairscale\nr_fastskycolor\n'
            'snd_mixspeed\ncl_alwaysrun\nhost_maxfps\n'
            'cfg_convert mixed.cfg\ncfg_convert short.cfg\ncfg_convert fte2.cfg\nexec configs/fte2.cfg\ngl_texturemode\n'
            'cfg_convert fte3.cfg\nbind w\nbind LSHOULDER\ncfg_save_aliases\n'
            'cfg_if_test\necho CFG_CONVERT_DONE\nquit\n')

        failures = []

        def check(condition, message):
            if not condition:
                failures.append(message)

        check(original.read_text(encoding="ascii") == qrack, "source config was overwritten")
        check((configs / "qrack notes_2.cfg").is_file(), "no collision-free Qrack output")
        check((configs / "qrack notes_3.cfg").is_file(), "repeat import replaced an earlier result")
        check(not list(configs.glob("binary_*.cfg")), "binary input was partially imported")
        converted = configs / "ezfixture_ezquake_2.cfg"
        check(converted.is_file(), "ezQuake format detection or packed config collision handling failed")
        if converted.is_file():
            lines = converted.read_text(encoding="utf-8").splitlines()
            commands = [line for line in lines if line and not line.startswith("//")]
            check('scr_crosshaircolor "0x010000"' in commands, "RGB bytes were treated as normalized floats")
            check('snd_mixspeed "22050"' in commands, "ezQuake rate did not map to the active SDL setting")
            check(not any(line.startswith("gl_cshiftpercent_damage ") for line in commands),
                  "invalid blend was applied")
            check(not any(line.startswith("sys_ticrate ") for line in commands), "server cvar was imported")
            check(not any("fixture-placeholder" in line for line in lines), "credential was copied")
            check('fov "60"' not in commands, "text inside a block comment was imported")
            check(all(len(line) < 1024 for line in commands), "converted command exceeds exec line limit")
            check(any(line.startswith("//") and "foreign_command hi" in line for line in lines),
                  "removed alias segment was not reported")
            for expected in ('gamma "0.5"', 'contrast "2"', 'scr_clock "3"', 'r_outline "0"',
                             'r_wateralpha "0.5"', 'bind "k" "toggle scr_crosshairalpha"',
                             'bind "n" "reset crosshair"',
                             'alias "cfg_if_test" "if volume >= 0 then echo CFG_IF_RAN"'):
                check(expected in commands, "ezQuake mapping missing: " + expected)
            check(not any(line.startswith(("scr_conback ", 'gl_caustics "1"')) for line in commands),
                  "an ezQuake setting with another meaning was copied as is")
            check(not any("cycle crosshair" in line or "no_such_setting" in line for line in commands),
                  "a bind kept a cvar command whose setting or values do not convert")
            check(sum(line.startswith("r_outline ") for line in commands) == 1, "an oversized bitmask was imported")
            check(not any(line.startswith('bind "i"') for line in commands),
                  "an ezQuake if on a bare word (a text comparison) was read as a setting")
            check('alias "supported_chain" "forward_alias"' in commands,
                  "alias chain kept a command whose definition could not be converted")
        check('"host_maxfps" is "144"' in output, "Qrack cl_maxfps did not apply, or host_maxfps replaced it")
        qrack_out = (configs / "qrack notes_2.cfg")
        if qrack_out.is_file():
            commands = qrack_out.read_text(encoding="utf-8").splitlines()
            check('scr_conalpha "0.4"' in commands and 'snd_mixspeed "48000"' in commands,
                  "Qrack gl_conalpha or snd_khz did not map")
        check('"topcolor" is "4"' in output and '"bottomcolor" is "5"' in output,
              "Qrack packed player colors did not apply")
        check('"host_maxfps" is "165"' in output and '"r_lerpmove" is "0"' in output,
              "Qrack shortcut did not load the CR-only config under the basedir")
        check('"host_maxfps" is "120"' in output and "CFG_RATE_RAN" in output,
              "renamed cvar did not survive alias execution")
        check('"fov" is "111"' in output and "CFG_ALIAS_RAN" in output,
              "later settings or the compatible alias command did not apply")
        check("CFG_IF_RAN" in output, "a converted if did not run in QSS-M")
        check("CFG_FORWARD_RAN" in output, "a compatible forward alias reference was dropped")
        check('"snd_mixspeed" is "22050"' in output, "the SDL mix rate setting did not apply")
        check('"crosshair" is "2"' in output, "the ezQuake dot did not become the QSS-M dot")
        check('"MOUSE4" = "echo keep this binding"' in output and "CFG_EXISTING_ALIAS" in output,
              "a foreign bulk reset removed an existing binding or alias")
        check('"CTRL" = "say gg :) (good game)"' in output,
              "an unsupported left binding blocked the valid right binding")
        fte_out = configs / "fte.cfg"
        check(fte_out.is_file(), "FTE conversion wrote no configs/fte.cfg")
        if fte_out.is_file():
            text = fte_out.read_text(encoding="utf-8")
            commands = [line for line in text.splitlines() if line and not line.startswith("//")]
            check(text.startswith("// converted by cfg_convert (fte)"),
                  "FTE was not detected over the ezhud hud_ settings")
            check("fixture-spectator" not in text and "fixture-qtv" not in text,
                  "an FTE-only password cvar was copied")
            leaked = [line for line in commands if line.split(" ")[0] in
                      ("com_protocolname", "net_master1", "r_nolerp_list", "sky", "pm_stepheight", "saved1")]
            check(not leaked, "engine, network, list or empty skybox settings were imported: %s" % leaked)
            check(not any(line.startswith("crosshair ") for line in commands),
                  "an FTE crosshair image number was imported as a QSS-M shape")
            for expected in ('gamma "0.5"', 'contrast "2.25"', 'cl_backspeed "400"', 'r_scale "2"',
                             'r_lerpmodels "0"', 'bind "o" "if volume < 0 then volume 0"',
                             'bind "p" "if scr_crosshairalpha > 0.5 then echo hi"',
                             'bind "u" "if volume < 0 then echo a else echo b"',
                             'bind "y" "if volume > 0 && scr_crosshairalpha < 1 then echo z"'):
                check(expected in commands, "FTE mapping missing: " + expected)
            check(not any(line.startswith('bind "g"') for line in commands), "a regex if was kept")
            check(not any(line.startswith(("vid_width ", "gl_farclip ")) for line in commands),
                  "an FTE automatic size or infinite far clip was copied")
            check("fixture-setinfo" not in text and "fixture-nested" not in text and "fixture-if" not in text,
                  "a password in setinfo, a bind body or an if was copied or reported")
            check('bind "q" "say hi"' in commands, "a bind lost its other commands with the password one")
            check(not any(line.startswith("cfg_save_") for line in commands), "a client's cfg_save_ setting was imported")
            check(not any("GL_BOGUS" in line for line in commands), "an unknown texture mode name was imported")
            check('bind "w" "echo CFG_UPPER_W"' in commands, "an uppercase letter key was not lowercased")
            check('bind "LSHOULDER" "echo CFG_PAD_LB"' in commands and 'bind "RTRIGGER" "echo CFG_PAD_RT"' in commands,
                  "FTE gamepad shoulder or trigger names did not map")
            check(not any("GP_START" in line for line in commands), "FTE GP_START was bound though Start is fixed here")
            check(not any("cfgzoom" in line for line in commands),
                  "a +alias was kept while its -alias did not convert")
            check('alias "+cfgok" "echo CFG_OK_DOWN"' in commands and 'alias "-cfgok" "echo CFG_OK_UP"' in commands,
                  "a +/- alias pair that converts was dropped")
            check('alias "cfg_commented" "echo CFG_LIVE"' in commands,
                  "a command after a comment in an alias body was kept")
            review = text.find("// --- review:")
            unused = text.find("// --- not used by QSS-M")
            check(0 < review < unused, "skipped entries were not split into review and unused blocks")
            if 0 < review < unused:
                check("unknown key" not in text[unused:] and "bind r " in text[review:unused],
                      "a lost binding was filed under unused")
                check("cfg_save_name" in text[unused:] and "cfg_save_name" not in text[review:unused],
                      "another client's own setting was filed under review")
        fte_default = configs / "fte_2.cfg"
        check(fte_default.is_file() and fte_default.read_text(encoding="utf-8").startswith(
              "// converted by cfg_convert (fte)"), "cfg_convert fte did not find id1/fte.cfg")
        check('"," is not bound' in output, 'FTE bind , "" did not clear the key')
        check('"ALT" = "echo CFG_LALT_SECOND"' in output,
              "a later bind of the same left/right key did not win, or the other side changed it")
        check('"j" = "echo CFG_UNCLOSED_RAN"' in output, "an unclosed quote was not closed at the line end")
        check('"gl_texturemode" is "nll"' in output, "FTE nll did not keep nearest mag with trilinear min")
        check('"scr_crosshairscale" is "1.5"' in output, "FTE crosshair pixels did not become a scale")
        check('"r_fastskycolor" is "0x000000"' in output, "FTE r_fastskycolour 0 did not stay black")
        mixed = configs / "mixed_imported.cfg"
        check(mixed.is_file(), "a config with mixed client names was not written as undetected")
        if mixed.is_file():
            text = mixed.read_text(encoding="utf-8")
            commands = [line for line in text.splitlines() if line and not line.startswith("//")]
            check("client not detected" in text.splitlines()[0], "mixed FTE/ezQuake names were not left undetected")
            check(not any(line.startswith(("crosshair ", "scr_crosshairscale ")) for line in commands),
                  "client-dependent crosshair settings were converted without a known client")
            check('scr_crosshaircolor "0xff0000"' in commands, "a shared mapping was dropped from an undetected config")
        short = configs / "short_imported.cfg"
        check(short.is_file() and not any(line.startswith("crosshair ") for line in
              short.read_text(encoding="utf-8").splitlines()),
              "s_khz alone was taken as ezQuake evidence")
        check('"gl_texturemode" is "lnl"' in output, "FTE two-letter ln was not read as mag/min then mip")
        fte2 = configs / "fte2.cfg"
        check(fte2.is_file() and 'gamma "1.3"' in fte2.read_text(encoding="utf-8").splitlines(),
              "FTE v_gammainverted (set later with seta) did not keep the gamma as is")
        check('"snd_mixspeed" is "44100"' in output, "FTE s_khz in hertz")
        check('"cl_alwaysrun" is "1"' in output, "FTE cl_run")
        check('"w" = "echo CFG_UPPER_W"' in output, "an uppercase letter bind did not reach the key")
        check('"LSHOULDER" = "echo CFG_PAD_LB"' in output, "a mapped FTE gamepad bind did not reach the button")
        check('"cfg_save_aliases" is "1"' in output, "an imported cfg_save_aliases 0 stopped saving aliases")
        check("to review:" in output and "not used by QSS-M" in output and "passwords left out" in output,
              "the summary does not separate review, unused and password counts")
        fte3 = configs / "fte3.cfg"
        if fte3.is_file():
            commands = fte3.read_text(encoding="utf-8").splitlines()
            for expected in ('gamma "0.5"', 'contrast "2.25"', 'cl_backspeed "400"'):
                check(expected in commands, "FTE name = value did not reach dependent settings: " + expected)
        else:
            check(False, "fte3.cfg was not written")
        check('"host_maxfps" is "200"' in output, "FTE cl_maxfps")
        if failures:
            raise AssertionError("\n".join(failures) + "\n" + output[-3200:])
        check_shareware(engine, paks, Path(directory) / "shareware")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--paks", type=Path, required=True)
    args = parser.parse_args()
    run(args.engine.resolve(), args.paks.resolve())
    print("cfg_convert regression passed")
