#!/usr/bin/env bash
# WiiU-PORT-LAB, GPL-3.0. Bring the decomp checkout (default ~/.cache/wpl/bt4, or $WPL_BT4_BUILD) to its HEAD with
# every patch of this folder applied, without touching its git state (no checkout, clean or worktree):
#   1. HEAD is exported with `git archive` to a temporary folder and all NNNN-*.patch are applied there in order;
#   2. every file a patch touches is compared with the checkout's; a differing one is copied over, the old copy saved
#      first in ~/.cache/wpl/bt4-sync-backup/<date>/ (an experiment left in the checkout is not lost);
#   3. the bitfield mirror port/build/bf_le is written again (the Wii U build compiles src/ from it).
# --check: only list the files that differ (exit 1 when any does).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
LAB="$(cd "$HERE/../../.." && pwd)"
D="${WPL_BT4_BUILD:-$HOME/.cache/wpl/bt4}"
CHECK=0; [ "${1:-}" = --check ] && CHECK=1
[ -d "$D/.git" ] || { echo "no decomp checkout at $D (scripts/bt4-host-build.sh makes it)"; exit 2; }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
git -C "$D" archive HEAD | tar -x -C "$T"
n=0
for p in "$HERE"/[0-9][0-9][0-9][0-9]-*.patch; do
  patch -s -p1 --binary -d "$T" -i "$p" || { echo "FAILED to apply $(basename "$p")"; exit 1; }
  n=$((n + 1))
done
files=$(grep -h '^+++ b/' "$HERE"/[0-9][0-9][0-9][0-9]-*.patch | sed 's|^+++ b/||; s|\t.*||' | sort -u)
B="$HOME/.cache/wpl/bt4-sync-backup/$(date +%Y%m%d-%H%M%S)"; changed=0
for f in $files; do
  [ -f "$T/$f" ] || continue
  if ! cmp -s "$T/$f" "$D/$f"; then
    changed=$((changed + 1)); echo "differs: $f"
    if [ "$CHECK" = 0 ]; then
      if [ -f "$D/$f" ]; then mkdir -p "$B/$(dirname "$f")"; cp -p "$D/$f" "$B/$f"; fi
      mkdir -p "$D/$(dirname "$f")"; cp "$T/$f" "$D/$f"
    fi
  fi
done
echo "$n patches; $changed files differed$([ "$CHECK" = 0 ] && [ "$changed" -gt 0 ] && echo ", copied (old ones in $B)")"
if [ "$CHECK" = 1 ]; then [ "$changed" = 0 ]; exit; fi
if [ "$changed" -gt 0 ]; then
  # shellcheck disable=SC1091
  source "$HOME/.local/share/wiiu-port-lab/bt4deps/env.sh"
  (cd "$D" && python3 "$LAB/ports/bt4/llvm/bitfields_le.py" rewrite port/build/bf_le >/dev/null) && echo "bf_le mirror written again"
fi
