#!/bin/bash
# Checks that Worker threads changes nothing the game does or shows
# (docs/DEVELOPMENT.md, "The thread model"): runs the game unthrottled with
# Worker threads Off and with each count given, and compares, frame by
# frame, the pictures captured and the hash of the emulated state (main
# memory, video memory, palettes, OAM and the ARM9's registers).
#
# usage: tools/perf/compare_threads.sh BRIGHT_DAWN ROM [options] [-- game arguments]
#   --data DIR      a user data folder to start from (its bright-dawn folder:
#                   the game built from your ROM, settings, saves); copied
#   --frames N      frames to run (default 1200)
#   --every K       capture every K frames (default 10)
#   --from F        first frame captured (default 1)
#   --threads LIST  counts to compare with Off (default "2 4 8")
#   --out DIR       where the runs go (default: a new temporary folder)
#   --reuse-off     keep the Off run already in --out, if there is one
# Game arguments (after --) are given to every run: inputs (--hold,
# --stick), --3d-resolution, --widescreen, --frame-rate and so on.
#
# Exit status 0 when every run matches Off. Nothing is written to the
# repository: the pictures are of your game, for you only.
set -euo pipefail

if [ $# -lt 2 ]; then
  sed -n '2,21p' "$0"
  exit 2
fi
bin=$(realpath "$1"); rom=$(realpath "$2"); shift 2
data=""; frames=1200; every=10; from=1; counts="2 4 8"; out=""; reuse=0
while [ $# -gt 0 ]; do
  case "$1" in
    --data) data=$(realpath "$2"); shift 2 ;;
    --frames) frames=$2; shift 2 ;;
    --every) every=$2; shift 2 ;;
    --from) from=$2; shift 2 ;;
    --threads) counts=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    --reuse-off) reuse=1; shift ;;
    --) shift; break ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
[ -z "$out" ] && out=$(mktemp -d -t bd-threads-XXXXXX)
mkdir -p "$out"

# A display for the window where there is none (CI, a terminal).
xvfb=""
if [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ] && command -v Xvfb >/dev/null; then
  export DISPLAY=:$((400 + RANDOM % 400))
  Xvfb "$DISPLAY" -screen 0 1920x1200x24 >/dev/null 2>&1 &
  xvfb=$!
  trap 'kill $xvfb 2>/dev/null || true' EXIT
  sleep 1
fi

run() {
  local tag=$1 threads=$2; shift 2
  local dir=$out/$tag home=$out/home_$tag
  rm -rf "$dir" "$home"; mkdir -p "$dir" "$home"
  [ -n "$data" ] && cp -r "$data" "$home/bright-dawn"
  XDG_DATA_HOME=$home "$bin" --unthrottled --mute --frames "$frames" --threads "$threads" \
    --capture "$dir/p.bmp" --capture-every "$every" --capture-from "$from" \
    --state-hash "$dir/state.txt" "$@" "$rom" > "$dir/run.out" 2>&1 || {
    echo "$tag: the game failed (see $dir/run.out)" >&2; return 1; }
  rm -rf "$home"
  touch "$dir/done"
}

if [ "$reuse" -eq 0 ] || [ ! -e "$out/off/done" ]; then run off off "$@"; fi
status=0
for n in $counts; do
  run "t$n" "$n" "$@"
  pictures=0; differ=0
  for p in "$out"/off/*.bmp; do
    pictures=$((pictures + 1))
    cmp -s "$p" "$out/t$n/$(basename "$p")" || { differ=$((differ + 1)); echo "t$n: $(basename "$p") differs"; }
  done
  states=$(wc -l < "$out/off/state.txt")
  if cmp -s "$out/off/state.txt" "$out/t$n/state.txt"; then state="same"; else
    state="differs from frame $(diff <(cut -d' ' -f1-2 "$out/off/state.txt") <(cut -d' ' -f1-2 "$out/t$n/state.txt") | grep -m1 '^<' | cut -d' ' -f2)"
  fi
  echo "threads $n: $((pictures - differ)) of $pictures pictures the same as Off; state hash of $states frames: $state"
  [ "$differ" -eq 0 ] && [ "$state" = "same" ] || status=1
done
echo "runs in $out"
exit $status
