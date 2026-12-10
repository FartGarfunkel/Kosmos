#!/usr/bin/env bash
# test_voxel_ops.sh: grid edits travel as operations (a sphere / a box), not as every voxel they change. A client and
# the host carve and fill a 2.5 cm wall; both machines must end with the same voxels, and the bytes stay small.
#   tools/test_voxel_ops.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27436}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
rm -rf "$root"; mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
"$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
sleep 2; A wait-ready >/dev/null; B wait-ready >/dev/null
W=$(A voxel.test wall 0.025 6 0 | j "d['entity']")
A ent.set "$W" Grid.destructible false >/dev/null   # (no pieces falling off: the counts compare exactly)
A net.host "$np" noupnp >/dev/null; B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
sleep 3
count() { $1 voxel.stats "$W" | j "d.get('voxels', d.get('count'))"; }
check "the wall arrived" "$(count B)" "$(count A)"
A admin.tp 1 "Test wall" 2 >/dev/null; sleep 1.5
read -r wx wy wz <<< "$(A ent.get "$W" | j "' '.join(str(v) for v in d['pos'])")"
A net.msgstats reset >/dev/null; c0=$(count A)
B voxel.carve $(python3 -c "print($wx+0.5, $wy+1.2, $wz)") 0.9 >/dev/null   # (a client's carve: ~190,000 voxels at 2.5 cm)
A voxel.carve $(python3 -c "print($wx-0.8, $wy+0.6, $wz)") 0.5 >/dev/null   # (the host's)
B voxel.carve $(python3 -c "print($wx-0.2, $wy+1.6, $wz)") 0.4 3 >/dev/null # (a client's fill with material 3)
sleep 2
ca=$(count A); cb=$(count B)
echo "     voxels: host $ca, client $cb"
check "both machines have the same voxels" "$ca" "$cb"
check "they changed" "$(python3 -c "print($ca != $c0)")" "True"
A net.msgstats | j "'     host in: %s; out: %s' % ({k: v for k, v in d['in'].items() if 'VOP' in k or 'VEDIT' in k}, {k: v for k, v in d['out'].items() if 'VOP' in k or 'VEDIT' in k})"
check "edits went as operations (no per-voxel messages)" "$(A net.msgstats | j "d['in'].get('C VEDIT',{}).get('msgs',0) + d['out'].get('S VEDIT',{}).get('msgs',0)")" "0"
check "a few dozen bytes each" "$(A net.msgstats | j "d['in'].get('C VOP',{}).get('bytes',0) < 200")" "True"
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
