#!/usr/bin/env bash
# Run trials_hd on a headless machine under Xvfb, logging to a file and saving
# periodic screenshots of the virtual display.
#
# Usage: [LOG_LEVEL=trace] [INPUT=script] [GAME_DATA_ROOT=dir] tools/headless_run.sh [seconds=60] [extra args...]
# HEADLESS_WIDTH / HEADLESS_HEIGHT override the default 1280x720 capture size.
# Physical controllers are excluded by default so the virtual pad is player one;
# an explicit SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT overrides that filter.
# Output goes to out/run/: trials_hd.log and shot_NNN.png (gitignored).
# GAME_DATA_ROOT defaults to the repo's assets/; set it empty to let the game
# find (or, on the setup screen, install) its own.
# INPUT names a tools/xsend.py script that is played against the display (keys
# act as controller input via --mnk_mode, which the port enables by default).
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
secs="${1:-60}"
shift || true
exe="${TRIALS_HD_EXE:-$root/out/build/linux-amd64-relwithdebinfo/trials_hd}"
out="$root/out/run"
mkdir -p "$out"
rm -f "$out"/shot_*.png "$out"/Xvfb_screen0 "$out"/trials_hd*.log "$out"/stdout.log "$out"/input.log

display=":$((90 + RANDOM % 100))"
# Scriptable virtual gamepad (src/virtual_pad.cpp), driven by xsend pad/axis lines.
pad_fifo="$out/pad.fifo"
rm -f "$pad_fifo" && mkfifo "$pad_fifo"
export TRIALS_HD_VIRTUAL_PAD="$pad_fifo"
Xvfb "$display" -screen 0 "${HEADLESS_WIDTH:-1280}x${HEADLESS_HEIGHT:-720}x24" -fbdir "$out" -nolisten tcp &
xvfb_pid=$!
game_pid=""
input_pid=""
trap 'kill "$input_pid" "$game_pid" "$xvfb_pid" 2>/dev/null || true' EXIT
sleep 1

# Renderer flags without a renderer choice pick that renderer (Vulkan is the
# default; WebGPU flags mean the WebGPU renderer).
args=("$@")
if [[ " ${args[*]} " != *" --gpu.driver="* && " ${args[*]} " != *" --gpu_plugin="* ]]; then
  if [[ " ${args[*]} " == *" --webgpu_"* ]]; then
    args+=(--gpu.driver=webgpu)
  elif [[ " ${args[*]} " == *" --vulkan_"* ]]; then
    args+=(--gpu.driver=vulkan)
  fi
fi
for i in "${!args[@]}"; do
  case "${args[$i]}" in
    --gpu_plugin=xenos) args[$i]=--gpu.driver=vulkan ;;
    --gpu_plugin=*) args[$i]="--gpu.driver=${args[$i]#--gpu_plugin=}" ;;
  esac
done
set -- "${args[@]}"

data_root="${GAME_DATA_ROOT-$root/assets}"
data_args=()
if [[ -n "$data_root" ]]; then
  data_args=(--game_data_root="$data_root")
fi
SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
  SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="${SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT:-0x0000/0x0000}" \
  DISPLAY="$display" "$exe" \
  ${data_args[@]+"${data_args[@]}"} --log_level="${LOG_LEVEL:-debug}" \
  --log_file="$out/trials_hd.log" --log_flush_interval=1 "$@" > "$out/stdout.log" 2>&1 &
game_pid=$!

if [[ -n "${INPUT:-}" ]]; then
  python3 "$root/tools/xsend.py" "$display" "$INPUT" "$out/Xvfb_screen0" "$out" "$pad_fifo" \
    > "$out/input.log" 2>&1 &
  input_pid=$!
fi

for ((i = 0; i < secs / 5; i++)); do
  sleep 5
  if ! kill -0 "$game_pid" 2>/dev/null; then
    break
  fi
  python3 "$root/tools/xwd_to_png.py" "$out/Xvfb_screen0" \
    "$(printf '%s/shot_%03d.png' "$out" "$i")" || true
done

if kill -0 "$game_pid" 2>/dev/null; then
  echo "still running after ${secs}s"
else
  wait "$game_pid" && rc=0 || rc=$?
  echo "exited with code $rc"
fi
