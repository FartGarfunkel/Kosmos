#!/usr/bin/env bash
# test_props_ground.sh: props saved resting on the ground, far from the player (no colliders there at Play start), must
# still rest there a few seconds into play (streaming holds them until their ground and colliders are in).
#   tools/test_props_ground.sh <userdir> <live-port>
set -u
ud="${1:?userdir}"; lp="${2:-8007}"; mode="${3:-on}"   # off: without the holds (shows the bug)
here="$(cd "$(dirname "$0")/.." && pwd)"
K() { KOSMOS_PORT=$lp "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
rm -rf "$ud"; mkdir -p "$ud"
"$here/tools/headless.sh" "$ud" --project sandbox --live-port "$lp" --editor &
sleep 2; K wait-ready >/dev/null
K world.flat 11 >/dev/null; sleep 1
T=$(K ent.list | j "[e['id'] for e in d if 'Terrain' in e['components']][0]")
ids=""
n="${4:-10}"
for i in $(seq 1 "$n"); do
  {
    x=$(python3 -c "import math;print(int(math.cos($i*2.39996)*(25+$i*470/$n)))"); z=$(python3 -c "import math;print(int(math.sin($i*2.39996)*(25+$i*470/$n)))")
    g=$(K stream.ground "$T" $x 0 $z | j "d['ground'][1]")
    id=$(K ent.create "Crate_${x}" "$T" RigidBody | j "d['id']")
    K ent.set "$id" pos "[$x, $(python3 -c "print($g+0.55)"), $z]" >/dev/null
    ids="$ids $id:$g"
  }
done
K scene.save "$ud/props.json" >/dev/null; K scene.load "$ud/props.json" >/dev/null; sleep 1
K stream.props "$mode" >/dev/null; K mode game >/dev/null 2>&1; K play >/dev/null; sleep 6
fails=0
for p in $ids; do
  id=${p%%:*}; g=${p##*:}
  read -r x y z <<< "$(K ent.get "$id" | j "' '.join(str(v) for v in d['pos'])")"
  gn=$(K stream.ground "$T" "$x" 0 "$z" | j "d['ground'][1]")   # (the ground where it is now: a crate may slide down a slope)
  ok=$(python3 -c "print($y > $gn - 0.3)")
  [ "$ok" = "True" ] || fails=$((fails+1))
  echo "$( [ "$ok" = True ] && echo ok || echo FAIL)   crate $id: ground $g, now $y"
done
K stream.status | j "'holds released %d, timed out %d' % (d['holdsReleased'], d['holdsTimedOut'])"
K quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
