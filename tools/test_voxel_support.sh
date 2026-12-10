#!/usr/bin/env bash
# test_voxel_support.sh: structural support. A 5x5x5 block standing on a one-voxel column: with Grid.support 0 it
# stays (it is connected); with support 20 (one neck voxel holds 20 voxels) it snaps off and falls; with 200 it holds.
#   tools/test_voxel_support.sh <userdir> <live-port>
set -u
ud="${1:?userdir}"; lp="${2:-8007}"
here="$(cd "$(dirname "$0")/.." && pwd)"
K() { KOSMOS_PORT=$lp "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
rm -rf "$ud"; mkdir -p "$ud"
"$here/tools/headless.sh" "$ud" --project sandbox --live-port "$lp" --game &
sleep 2; K wait-ready >/dev/null
run() {   # support -> pieces that fell
  W=$(K voxel.test wall 0.25 8 0 | j "d['entity']")
  K voxel.box "$W" -50 0 -50 50 60 50 0 >/dev/null              # (empty it)
  K voxel.box "$W" 0 0 0 7 0 7 2 >/dev/null                     # base slab (the anchor layer)
  K voxel.box "$W" 3 1 3 3 4 3 2 >/dev/null                     # a one-voxel column
  K voxel.box "$W" 1 5 1 5 9 5 2 >/dev/null                     # a 5x5x5 block on it (125 voxels)
  K ent.set "$W" Grid.support "$1" >/dev/null; K ent.set "$W" Grid.destructible true >/dev/null
  n=$(K voxel.split "$W" | j "d.get('pieces',0) + d.get('debris',0)")
  echo "$n"
  K ent.delete "$W" >/dev/null
}
check "support off: the block stays on its column" "$(run 0)" "0"
check "support 20: the block snaps off (1 piece)" "$(run 20)" "1"
check "support 200: the column holds it" "$(run 200)" "0"
K quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
