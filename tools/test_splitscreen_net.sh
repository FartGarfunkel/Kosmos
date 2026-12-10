#!/usr/bin/env bash
# test_splitscreen_net.sh: a client with two split-screen players drops (killed), comes back within 60 s and gets
# BOTH players back (the same entities, with what the server kept: health); records exist for player 2 too.
#   tools/test_splitscreen_net.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27422}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
startB() {
  "$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
  sleep 2; B wait-ready >/dev/null
  B input.vpad add >/dev/null; B input.vpad add >/dev/null
  B input.vpad 0 A 3 >/dev/null; sleep 0.3          # (pad 0: player 1's own, touched first)
  B input.vpad 1 Start 3 >/dev/null; sleep 1        # (Start on another pad: player 2 joins)
  B net.join "127.0.0.1:$np" >/dev/null
  for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "3" ] && break; sleep 0.5; done
}
mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
sleep 2; A wait-ready >/dev/null
A net.host "$np" noupnp >/dev/null
startB
check "three players (host + 2 split-screen)" "$(A net.status | j "len(d['players'])")" "3"
ids=$(A net.status | j "' '.join(str(p['entity']) for p in sorted(d['players'], key=lambda p:p['entity']) if p['peer']==1)")
p1=${ids%% *}; p2=${ids##* }
echo "client players: $p1 $p2"
A health.damage "$p2" 40 >/dev/null; sleep 1
check "player 2 hurt on the client too (<= 60, as the server)" "$(python3 -c "print($(B health.get player2 | j "d['current']") <= 60.5 and abs($(B health.get player2 | j "d['current']") - $(A health.get "$p2" | j "d['current']")) < 3)")" "True"
A net.players save >/dev/null
check "a record for player 2" "$(A net.players | j "len([k for k in d['records'] if k.endswith('__2')])")" "1"
# a drop: the client's process is killed (no goodbye)
pkill -9 -f "userdir $root/b " ; sleep 33   # (the server notices the silence after 30 s)
check "both players kept for a reconnect" "$(A net.players | j "len(d['waiting'])")" "2"
startB; sleep 3
check "player 1 is the same entity" "$(B kits.status | j "d['players'][0]['entity']")" "$p1"
check "player 2 is the same entity" "$(B kits.status | j "d['players'][1]['entity']")" "$p2"
h2=$(B health.get player2 | j "d['current']"); h2a=$(A health.get "$p2" | j "d['current']"); echo "     player 2 health: client $h2 server $h2a"
check "player 2 keeps what the server had (health below full)" "$(python3 -c "print($h2a < 100 and abs($h2-$h2a) < 3)")" "True"
check "nobody waiting any more" "$(A net.players | j "len(d['waiting'])")" "0"
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
