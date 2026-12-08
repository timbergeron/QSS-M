#!/usr/bin/env bash
#
# Run QSS-M under Valgrind Memcheck through a set of scripted scenarios.
#
# Usage: run-valgrind.sh [scenarios]
#
#   scenarios  comma-separated list, or a preset (default: $VALGRIND_SCENARIOS,
#              else "full"):
#                quick  sp,mp   (the two lifecycle scenarios)
#                full   sp,demo,ui,mp
#              Individual scenarios:
#                smoke  load start, a few frames, quit
#                sp     map/changelevel/save/load/restart cycles with combat
#                demo   shareware demo playback, record our own demo (replayed
#                       only with registered data: shareware blocks demos/)
#                ui     menus, validators, renderer/audio toggles, vid_restart
#                mp     crmod7 dedicated server + UDP client: signon, chat,
#                       rcon changelevel, reconnect, rcon quit
#
# Environment:
#   VALGRIND_TRACK_FDS=1      add --track-fds=yes (leaked fds/sockets)
#   VALGRIND_EXTRA_ARGS="..." extra Memcheck options
#   VALGRIND_FRAME_WAITS=N    'wait' frames per settle step (default 10)
#
# Each scenario writes artifacts/valgrind-<name>.log (Memcheck) and
# artifacts/console-<name>.log (engine stdout). Each script is split into
# stage cfgs at every load: the engine execs <game>/connect.cfg ~0.9s after a
# signon completes (CL_SignonReply), and connect.cfg chains to the next stage,
# so a step only runs once the player is really spawned however long the load
# took under Valgrind. A scenario fails, with its own reason, when:
#   memcheck  Memcheck reported errors (exit $memcheck_exit)
#   timeout   the process hung
#   engine    the engine exited non-zero for any other reason
#   outcome   a completion marker is missing (early Host_Error/Sys_Error,
#             dropped command, a load that never signed on) or a failure
#             line such as a refused save/load or an unexpected signon
#             reached the console
# The script exits 3 if any scenario hit a Memcheck error only, else 1.
# Scripts end with menu_main + toggleconsole before quit: plain quit opens the
# confirm menu unless the console holds key focus, and signon hands focus to
# the game whenever the window has input focus.

set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
quake_dir="$repo_root/Quake"
artifacts_dir="$repo_root/artifacts"
binary="$quake_dir/quakespasm-valgrind"
supp_file="$script_dir/valgrind.supp"
stdin_stub="$artifacts_dir/stdin.txt"
combined_log="$artifacts_dir/valgrind-combined.log"
summary_file="$artifacts_dir/valgrind-summary.txt"
server_mod="crmod7"
server_dir="$quake_dir/$server_mod"
server_port=26001
rcon_pass="ci_valgrind_rcon"
timeout_kill_after=20s
memcheck_exit=99
frame_waits="${VALGRIND_FRAME_WAITS:-10}"

scenarios="${1:-${VALGRIND_SCENARIOS:-full}}"
case "$scenarios" in
  quick) scenarios="sp,mp" ;;
  full)  scenarios="sp,demo,ui,mp" ;;
esac

if [ ! -x "$binary" ]; then
  echo "Missing valgrind binary at $binary; run build-linux-valgrind.sh first." >&2
  exit 1
fi
if ! command -v valgrind >/dev/null 2>&1; then
  echo "valgrind not found" >&2
  exit 1
fi

mkdir -p "$artifacts_dir"
rm -f "$artifacts_dir"/valgrind-*.log "$artifacts_dir"/console-*.log \
  "$combined_log" "$summary_file" "$stdin_stub"
printf "\n" > "$stdin_stub"

valgrind_args=(
  --tool=memcheck
  --leak-check=full
  --show-leak-kinds=definite,indirect
  --errors-for-leak-kinds=definite
  --track-origins=yes
  --num-callers=32
  --keep-debuginfo=yes
  --suppressions="$supp_file"
  --error-exitcode=$memcheck_exit
)
if [ "${VALGRIND_TRACK_FDS:-0}" = 1 ]; then
  valgrind_args+=(--track-fds=yes)
fi
if [ -n "${VALGRIND_EXTRA_ARGS:-}" ]; then
  # shellcheck disable=SC2206
  valgrind_args+=($VALGRIND_EXTRA_ARGS)
fi

client_args=(-basedir "$quake_dir" -heapsize 256000 -zone 1024)

# Use headless drivers to avoid needing a display/audio device on CI.
export SDL_AUDIO_DRIVER=dummy
export QSS_NOSTDIN=1

temp_dirs=()
server_pid=""

cleanup() {
  if [ -n "$server_pid" ]; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  local d
  for d in "${temp_dirs[@]+"${temp_dirs[@]}"}"; do
    case "$d" in
      "$quake_dir"/ci_valgrind_*) rm -rf "$d" ;;
    esac
  done
}
trap cleanup EXIT

run_with_timeout() {
  timeout --signal=TERM --kill-after="$timeout_kill_after" "$@"
}

# settle [n]: emit n 'wait' lines (default $frame_waits) so the engine runs
# real frames between steps.
settle() {
  local n="${1:-$frame_waits}" i
  for ((i = 0; i < n; i++)); do
    echo "wait"
  done
}

# Every step echoes a marker so a failing log shows how far the script got.
step() {
  echo "echo VALGRIND_STEP $1"
}

make_game_dir() {
  local name="$1" dir
  dir="$quake_dir/ci_valgrind_${name}_$$"
  rm -rf "$dir"
  mkdir -p "$dir"
  temp_dirs+=("$dir")
  printf '%s' "$dir"
}

failures=()
results=()
nonmemcheck_failure=0

record_result() {
  local name="$1" status="$2" note="$3"
  results+=("$(printf '%-9s %-5s %s' "$name" "$status" "$note")")
  if [ "$status" = "FAIL" ]; then
    failures+=("$name")
    case "$note" in
      memcheck:*) ;;
      *) nonmemcheck_failure=1 ;;
    esac
  fi
}

append_logs() {
  local name="$1" f
  for f in "$artifacts_dir/valgrind-$name.log" "$artifacts_dir/console-$name.log" \
           "$artifacts_dir/valgrind-$name-server.log" "$artifacts_dir/console-$name-server.log"; do
    [ -f "$f" ] || continue
    {
      echo "==== $(basename "$f") ===="
      cat "$f"
      echo
    } >> "$combined_log"
  done
}

memcheck_summary() {
  local log="$1"
  [ -f "$log" ] || { echo "no log"; return; }
  # the last process in the log is the engine (earlier pids are helpers)
  grep -E "ERROR SUMMARY|definitely lost" "$log" | tail -n 2 | sed 's/^==[0-9]*== *//; s/ (suppressed.*//' | tr '\n' ';' | sed 's/;$//'
}

# Console lines that mean a scripted step did not do what it was meant to.
outcome_failures='VALGRIND_UNEXPECTED_SIGNON|Host_Error|SV_Error|Sys_Error|ERROR: couldn.t open|Can.t savegame|Not playing a local game|couldn.t exec ci_|CL_Connect.*failed|Connection refused|No response|Not recording a demo|enable autodemo'

# check_process <label> <status> <timeout> <console log> <valgrind log> <marker>
# Prints "<kind>: <reason>" and returns non-zero when the run failed.
check_process() {
  local label="$1" status="$2" limit="$3" console="$4" vglog="$5" marker="$6" bad last
  if [ "$status" -eq 124 ] || [ "$status" -eq 137 ]; then
    last="$(grep -o 'VALGRIND_STEP [A-Za-z0-9_]*' "$console" 2>/dev/null | tail -n 1 || true)"
    echo "timeout: $label timed out after $limit (last: ${last:-none})"
    return 1
  fi
  if ! grep -q "$marker" "$console" 2>/dev/null; then
    last="$(grep -o 'VALGRIND_STEP [A-Za-z0-9_]*' "$console" 2>/dev/null | tail -n 1 || true)"
    echo "outcome: $label never reached $marker (last: ${last:-none})"
    return 1
  fi
  bad="$(grep -E -m 3 "$outcome_failures" "$console" 2>/dev/null | tr '\n' ';' || true)"
  if [ -n "$bad" ]; then
    echo "outcome: $label console reported: $bad"
    return 1
  fi
  if [ "$status" -eq "$memcheck_exit" ]; then
    echo "memcheck: $label ($(memcheck_summary "$vglog"))"
    return 1
  fi
  if [ "$status" -ne 0 ]; then
    echo "engine: $label exited $status"
    return 1
  fi
  return 0
}

# run_client <name> <timeout> <autoexec body>
run_client() {
  local name="$1" limit="$2" body="$3" dir status reason
  local vglog="$artifacts_dir/valgrind-$name.log"
  local console="$artifacts_dir/console-$name.log"
  local marker="VALGRIND_DONE_$name"

  dir="$(make_game_dir "$name")"
  # Drive the run through a per-game autoexec. +exec on the command line can
  # be delayed behind quake.rc/startdemos and argv is capped at 50 entries.
  write_stages "$dir" "$body
echo $marker
menu_main
toggleconsole
quit"

  echo "::group::valgrind scenario $name"
  set +e
  (cd "$quake_dir" && run_with_timeout "$limit" xvfb-run -a -s "-screen 0 1024x768x24" \
    valgrind "${valgrind_args[@]}" --log-file="$vglog" \
    ./quakespasm-valgrind "${client_args[@]}" -game "$(basename "$dir")" \
    <"$stdin_stub" >"$console" 2>&1)
  status=$?
  set -e
  echo "::endgroup::"

  if reason="$(check_process "$name" "$status" "$limit" "$console" "$vglog" "$marker")"; then
    record_result "$name" ok "$(memcheck_summary "$vglog")"
  else
    record_result "$name" FAIL "$reason"
  fi
  append_logs "$name"
}

# loaded <step name> [settle frames]: placed right after a command that loads
# a map (map, changelevel, load, restart, connect, playdemo). The rest of the
# script waits for that load's signon, then lets the world run a little.
loaded() {
  echo "@loaded $1 ${2:-5}"
}

# write_stages <game dir> <script>: split the script at each @loaded marker
# into ci_stage_N.cfg files. The line before a marker is the load command; just
# ahead of it the stage arms ci_continue to exec the next stage, and
# connect.cfg (run by the engine after every completed signon) calls
# ci_continue. Every stage disarms it first, so a signon nobody asked for is
# reported instead of skipping ahead.
write_stages() {
  local dir="$1" script="$2" n=0 line name frames
  local -a lines=()
  local disarm='alias ci_continue "echo VALGRIND_UNEXPECTED_SIGNON"'

  flush_stage() {
    printf '%s\n' "${lines[@]+"${lines[@]}"}" > "$dir/ci_stage_$n.cfg"
  }

  lines=("$disarm")
  while IFS= read -r line; do
    case "$line" in
      "@loaded "*)
        read -r _ name frames <<< "$line"
        local load="${lines[${#lines[@]}-1]}"
        unset 'lines[${#lines[@]}-1]'
        lines+=("$(step "$name")" "alias ci_continue \"exec ci_stage_$((n + 1)).cfg\"" "$load")
        flush_stage
        n=$((n + 1))
        lines=("$disarm" "$(step "${name}_spawned")")
        while IFS= read -r line; do lines+=("$line"); done < <(settle "$frames")
        ;;
      *)
        lines+=("$line")
        ;;
    esac
  done <<< "$script"
  flush_stage
  echo "ci_continue" > "$dir/connect.cfg"
  echo "exec ci_stage_0.cfg" > "$dir/autoexec.cfg"
}

scenario_smoke() {
  run_client smoke 240s "$(cat <<EOF
map start
$(loaded map_start 3)
EOF
)"
}

# One single-player lifecycle pass: load, level change, combat, save/load
# round trip, restart, death/respawn, cache flush and a full disconnect.
sp_cycle() {
  local n="$1"
  cat <<EOF
map start
$(loaded "c${n}_map_start")
changelevel e1m1
$(loaded "c${n}_changelevel")
god
impulse 9
impulse 7
+attack
$(settle)
-attack
+forward
$(settle 5)
-forward
$(step "c${n}_save")
save ci_valgrind
$(settle 2)
load ci_valgrind
$(loaded "c${n}_load")
restart
$(loaded "c${n}_restart")
map e1m2
$(loaded "c${n}_map_e1m2")
god
kill
$(settle)
$(step "c${n}_flush")
flush
$(settle 3)
$(step "c${n}_disconnect")
disconnect
$(settle 2)
EOF
}

scenario_sp() {
  run_client sp 2700s "$(sp_cycle 1)
$(sp_cycle 2)
map start
$(loaded final_map_start 3)
disconnect"
}

scenario_demo() {
  # Shareware mode refuses loose files in subdirectories, so our own recording
  # (written to <game>/demos/) can only be replayed with registered data.
  local replay=""
  if [ -f "$quake_dir/id1/pak1.pak" ]; then
    replay="playdemo demos/ci_valgrind_rec
$(loaded playdemo_own 20)
stopdemo
$(settle 2)"
  fi
  run_client demo 1500s "$(cat <<EOF
playdemo demo1
$(loaded playdemo_demo1 40)
stopdemo
$(settle 2)
playdemo demo2
$(loaded playdemo_demo2 20)
disconnect
$(settle 2)
map start
$(loaded record_map)
$(step record)
record ci_valgrind_rec
$(settle 2)
+attack
+forward
$(settle)
-attack
-forward
$(step stop)
stop
disconnect
$(settle 2)
${replay}
EOF
)"
}

scenario_ui() {
  local menus="main singleplayer multiplayer setup options keys mouse sound game hud crosshair console video graphics sky misc mods demos maps credits"
  local m menu_steps=""
  for m in $menus; do
    menu_steps+="menu_$m"$'\n'"$(settle 2)"$'\n'
  done
  run_client ui 1500s "$(cat <<EOF
$(step validators)
menu_search_validate
mods_validate
$(step menus)
${menu_steps}togglemenu
$(settle 2)
map start
$(loaded map_start)
$(step renderer_toggles)
r_shadows 1
r_outline 1
r_alphasort 0
gl_texturemode GL_NEAREST
fog 0.05 0.3 0.3 0.3
$(settle 3)
r_shadows 0
r_outline 0
r_alphasort 1
gl_texturemode GL_LINEAR_MIPMAP_LINEAR
fog 0
$(settle 2)
$(step screenshot)
screenshot
$(settle 2)
$(step audio)
play misc/talk.wav
soundlist
snd_restart
$(settle 3)
$(step vid_restart)
vid_restart
$(settle 5)
$(step flush)
flush
$(settle 3)
$(step writeconfig)
writeconfig ci_valgrind
disconnect
$(settle 2)
EOF
)"
}

scenario_mp() {
  local name=mp limit=1200s server_limit=1500s
  local vglog="$artifacts_dir/valgrind-$name-server.log"
  local console="$artifacts_dir/console-$name-server.log"
  local server_status=0 reason i

  if [ ! -f "$server_dir/progs.dat" ]; then
    record_result "$name" skip "$server_dir/progs.dat not found"
    return
  fi

  # Run the server from a throwaway game dir that links CRMod7's progs, so the
  # real crmod7/autoexec.cfg (and config.cfg) of a local checkout stay untouched.
  local server_game_dir f
  server_game_dir="$(make_game_dir server)"
  for f in progs.dat csprogs.dat; do
    if [ -f "$server_dir/$f" ]; then
      ln -s "$server_dir/$f" "$server_game_dir/$f"
    fi
  done
  cat > "$server_game_dir/autoexec.cfg" <<EOF
sv_public 0
// Valgrind slows both ends ~50x: don't drop a client that takes more than
// the default 10s to ack its first reliable message
net_connecttimeout 120
rcon_password $rcon_pass
map start
echo VALGRIND_SERVER_READY
EOF

  echo "Starting $server_mod dedicated server on port $server_port"
  (cd "$quake_dir" && exec timeout --signal=TERM --kill-after="$timeout_kill_after" "$server_limit" \
    valgrind "${valgrind_args[@]}" --log-file="$vglog" \
    ./quakespasm-valgrind -basedir "$quake_dir" -game "$(basename "$server_game_dir")" \
    -dedicated 4 -port "$server_port" \
    <"$stdin_stub" >"$console" 2>&1) &
  server_pid=$!

  for ((i = 0; i < 240; i++)); do
    if grep -q VALGRIND_SERVER_READY "$console" 2>/dev/null; then
      break
    fi
    if ! kill -0 "$server_pid" 2>/dev/null; then
      break
    fi
    sleep 1
  done
  if ! grep -q VALGRIND_SERVER_READY "$console" 2>/dev/null; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
    server_pid=""
    record_result "$name" FAIL "server never became ready"
    append_logs "$name"
    return
  fi

  run_client "$name" "$limit" "$(cat <<EOF
rcon_password $rcon_pass
net_connecttimeout 120
name ci_valgrind
color 4 12
connect 127.0.0.1:$server_port
$(loaded connect)
$(step chat)
say hello from valgrind
say_team team hello
setinfo ci_key ci_value
status
ping
pings
pext
+attack
+forward
$(settle)
-attack
-forward
rcon changelevel e1m1
$(loaded rcon_changelevel)
$(step rcon_status)
rcon status
$(settle 5)
$(step disconnect)
disconnect
$(settle 5)
connect 127.0.0.1:$server_port
$(loaded reconnect)
$(step rcon_quit)
rcon quit
$(settle 20)
disconnect
EOF
)"

  # The client asked the server to quit over rcon; give its leak check time
  # to finish before forcing it down.
  set +e
  for ((i = 0; i < 180; i++)); do
    kill -0 "$server_pid" 2>/dev/null || break
    sleep 1
  done
  if kill -0 "$server_pid" 2>/dev/null; then
    echo "server still running after the client finished; terminating" >&2
    kill "$server_pid" 2>/dev/null
    wait "$server_pid"
    server_status=124
  else
    wait "$server_pid"
    server_status=$?
  fi
  set -e
  server_pid=""

  if ! reason="$(check_process "$name-server" "$server_status" "$server_limit" "$console" "$vglog" VALGRIND_SERVER_READY)"; then
    record_result "$name-server" FAIL "$reason"
  elif [ "$(grep -c "entered the game" "$console")" -lt 2 ]; then
    # connect and reconnect each announce a spawn (CRMod is silent on changelevel)
    record_result "$name-server" FAIL "outcome: server saw $(grep -c "entered the game" "$console") of 2 spawns"
  elif ! grep -q "^map: *e1m1" "$console"; then
    record_result "$name-server" FAIL "outcome: rcon changelevel never reached e1m1"
  elif [ "$(grep -c "^Client ci_valgrind removed" "$console")" -lt 2 ]; then
    record_result "$name-server" FAIL "outcome: server didn't see both client disconnects"
  else
    record_result "$name-server" ok "$(memcheck_summary "$vglog")"
  fi
  append_logs "$name"
}

IFS=',' read -r -a scenario_list <<< "$scenarios"
for s in "${scenario_list[@]}"; do
  s="${s// /}"
  [ -n "$s" ] || continue
  if ! declare -F "scenario_$s" >/dev/null; then
    echo "Unknown scenario: $s" >&2
    exit 2
  fi
  echo "=== scenario $s ==="
  "scenario_$s"
done

{
  echo "Valgrind scenarios: $scenarios"
  printf '%s\n' "${results[@]}"
} | tee "$summary_file"

if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
  {
    echo "### Valgrind"
    echo '```'
    cat "$summary_file"
    echo '```'
  } >> "$GITHUB_STEP_SUMMARY"
fi

if [ "${#failures[@]}" -gt 0 ]; then
  echo
  for s in "${failures[@]}"; do
    for f in "$artifacts_dir/valgrind-$s.log" "$artifacts_dir/console-$s.log"; do
      [ -f "$f" ] || continue
      echo "==== $(basename "$f") (tail) ===="
      tail -n 120 "$f"
    done
  done
  echo "Failed: ${failures[*]}" >&2
  if [ "$nonmemcheck_failure" -eq 0 ]; then
    exit 3
  fi
  exit 1
fi
