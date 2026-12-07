#!/usr/bin/env bash
# Build quakespasm.pak for the release packages. This engine never loads it, but
# the in-game updater in 1.7.0 rejects a package without it and installs it over
# the player's copy, which another QuakeSpasm in the same folder may be using.
set -euo pipefail

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
output_dir=$(CDPATH= cd -- "${1:?usage: build.sh <output directory>}" && pwd)

cd "$script_dir"
bash ../qssm_pak/createpak.sh "$output_dir/quakespasm.pak" \
  gfx/conback.lmp maps/*.ent default.cfg
