#!/usr/bin/env bash
# test_net_saveload.sh: the host loads a save while a client is connected: the client gets the loaded world again and
# stays in the session with its player (and what it carried).
#   tools/test_net_saveload.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27435}"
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
A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
A net.host "$np" noupnp >/dev/null; B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
me=$(B kits.status | j "d['players'][0]['entity']")
A inv.give "$me" coin 5 >/dev/null; sleep 1
e0=$(B terrain.info 2 | j "d['editSeq']")
A save.game nettest >/dev/null; sleep 2
# after the save: the world changes (the chest goes, the ground is dug), and the client earns coins
A ent.delete Chest >/dev/null; A voxel.terrain 2 dig sphere 0 -6 0 2 >/dev/null; A inv.give "$me" coin 7 >/dev/null; sleep 1.5
check "client sees the chest gone" "$(B ent.find Chest | j "d['count']")" "0"
check "client sees the dug ground" "$(B terrain.info 2 | j "d['editSeq']")" "$((e0 + 1))"
A save.load nettest >/dev/null
for i in $(seq 1 40); do [ "$(B net.status | j "d.get('role','')")" = "client" ] && [ "$(B ent.find Chest | j "d['count']")" = "1" ] && break; sleep 0.5; done
sleep 2
check "client still in the session" "$(B net.status | j "d['role']")" "client"
check "client has the loaded world (the chest is back)" "$(B ent.find Chest | j "d['count']")" "1"
check "client's ground is the save's (no dig)" "$(B terrain.info 2 | j "d['editSeq']")" "$e0"
check "two players on the host" "$(A net.status | j "len(d['players'])")" "2"
me2=$(B kits.status | j "d['players'][0]['entity']")
check "client's player is back as the save had it (5 coins, not 12)" "$(A inv.count "$me2" coin)|$(B inv.count player coin)" "5|5"
check "client sees the host's player" "$(B ent.get 34 >/dev/null 2>&1; B net.status | j "len(d['players'])")" "2"
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
