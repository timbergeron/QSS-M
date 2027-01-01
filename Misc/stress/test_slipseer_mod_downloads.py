"""Check the actual Slipseer allowlist and archive checks without SDL."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
menu = (root / "Quake/menu.c").read_text()


def function(name):
    start = re.search(r"^static [^\n]+\b" + name + r"\s*\([^;]*?\n\{", menu, re.M).start()
    return menu[start : menu.index("\n}", start) + 2]


names = [
    "M_DownloadMods_InstallDirNameOkay",
    "M_DownloadMods_SHA256StringOkay",
    "M_DownloadMods_SlipseerUrlAllowed",
    "M_DownloadMods_SlipseerFilenameOkay",
    "M_DownloadMods_SlipseerAssetAllowed",
]
source = r'''
#include <assert.h>
#include <ctype.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
typedef bool qboolean;
#define MAX_QPATH 64
#define q_strcasecmp strcasecmp
#define q_isxdigit isxdigit
static bool trusted = true;
static bool CL_DownloadRepoIsQ1Tools(void) { return trusted; }
''' + "\n".join(map(function, names)) + r'''
int main(void)
{
    const char *hrot = "https://www.slipseer.com/index.php?resources/hrot-jam.687/download";
    const char *mc = "https://www.slipseer.com/index.php?resources/minecraft-jam-2.648/download";
    const char *quad = "https://www.slipseer.com/index.php?resources/hrot-jam-quad-pack-update.687/version/1387/download&file=9052";
    const char *hash = "1aa0bb3866567868aec19d6b521affa4ef7c903e293544bca017a06c22a7f8f6";
    assert(M_DownloadMods_SlipseerAssetAllowed(hrot, "hrot_jam.zip", hash));
    assert(M_DownloadMods_SlipseerAssetAllowed(mc, "mcj2_upd1.zip", hash));
    assert(M_DownloadMods_SlipseerAssetAllowed(quad, "hrot_jam.zip", hash));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "foo.zip", ""));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "foo.zip", "invalid"));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "../foo.zip", hash));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "nested/foo.zip", hash));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "notanarchive.exe", hash));
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "bad\nfile.zip", hash));
    assert(!M_DownloadMods_SlipseerUrlAllowed("http://www.slipseer.com/index.php?resources/hrot-jam.687/download"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com.evil/index.php?resources/hrot-jam.687/download"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com@localhost/index.php?resources/hrot-jam.687/download"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/download&next=x"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/download#extra"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/%2e%2e.687/download"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387/download"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387/download&file="));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version//download&file=9052"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387/download&file=9052&next=x"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387/download&file=9052#extra"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387/download&file=../9052"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/13x7/download&file=9052"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/download&file=9052"));
    assert(!M_DownloadMods_SlipseerUrlAllowed("https://www.slipseer.com/index.php?resources/hrot-jam.687/version/1387"));
    trusted = false;
    assert(!M_DownloadMods_SlipseerAssetAllowed(hrot, "hrot_jam.zip", hash));
    return 0;
}
'''
transfer = function("M_DownloadMods_RunTransfer")
assert re.search(
    r"if \(M_DownloadMods_SlipseerUrlAllowed\(url\)\)\s+curl_easy_setopt\(curl, CURLOPT_FOLLOWLOCATION, 0L\)",
    transfer,
)
assert transfer.index("M_Update_CurlOptions") < transfer.index("CURLOPT_FOLLOWLOCATION")
worker = function("M_DownloadMods_RunArchivePart")
assert worker.index("M_DownloadMods_VerifySHA256") < worker.index("ZIP_ExtractMod")
assert "M_DownloadMods_SlipseerAssetAllowed" not in function("M_DownloadMods_ParseManifestParts")
assert "M_DownloadMods_SlipseerAssetAllowed" in function("M_DownloadMods_ParseManifestAsset")
assert "M_DownloadMods_SlipseerAssetAllowed" in function("M_DownloadMods_StartInstall")

with tempfile.TemporaryDirectory(prefix="qssm-slipseer-") as tmp:
    tmp = Path(tmp)
    (tmp / "test.c").write_text(source)
    subprocess.run(
        shlex.split(os.environ.get("CC", "cc"))
        + ["-std=c11", "-Wall", "-Wextra", "-Werror", str(tmp / "test.c"), "-o", str(tmp / "test")],
        check=True,
    )
    subprocess.run([str(tmp / "test")], check=True)
print("Slipseer mod download checks passed")
