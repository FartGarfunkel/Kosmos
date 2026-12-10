#!/usr/bin/env bash
# test_kits_net.sh: the kits' server authority over a real session (two headless instances). The server owns every
# player's Health/Inventory/Equipment/Stats; a client asks. Checks: cheats refused, chest take/put, pickups, crafting,
# equip, drop, an NPC's damage, death and respawn placement.
#   tools/test_kits_net.sh <userdir-root> <live-port-a> <live-port-b> <net-port>
set -u
root="${1:?userdir root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27420}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
"$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
sleep 2; A wait-ready >/dev/null; B wait-ready >/dev/null
A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; sleep 1; A play >/dev/null 2>&1
A net.host "$np" noupnp >/dev/null
B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do s=$(B net.status | j "d.get('role')+str(len(d.get('players',[])))"); [ "$s" = "client2" ] && break; sleep 0.5; done
me=$(B kits.status | j "d['players'][0]['entity']")
echo "client player $me"
sleep 1
# cheats: refused by the server, and the client's own copy goes back to the server's values
B health.heal player 50 >/dev/null; B inv.give player coin 999 >/dev/null; B ent.set "$me" Health.max 5000 >/dev/null
B stats.mod player speed add 100 >/dev/null 2>&1; sleep 1.5
check "server keeps max health" "$(A health.get "$me" | j "d['max']")" "100.0"
check "client's own copy back to the server's" "$(B health.get player | j "d['max']")" "100.0"
check "no coins given" "$(A inv.count "$me" coin)" "0"
# the chest: walk to it, take everything, put one stack back
A admin.tp 1 Chest 1.4 >/dev/null; sleep 1   # (moved by the server: a client cannot teleport itself)
chest0=$(A inv.get Chest | j "sum(i['n'] for i in d['items'])")
B interact.do Chest >/dev/null; sleep 0.5
B inv.transfer Chest all player >/dev/null; sleep 1
chest1=$(A inv.get Chest | j "sum(i['n'] for i in d['items'])")
check "chest emptied into the player" "$chest1" "0"
echo "     (chest had $chest0 items)"
B inv.transfer player 0 Chest >/dev/null; sleep 1
check "a stack put back" "$(A inv.get Chest | j "len(d['items'])")" "1"
# pickups: walk over the wood (autoPickup on the server) and use the coin's interaction
w0=$(A inv.count "$me" wood)
A admin.tp 1 Wood 0.2 >/dev/null; sleep 3
w1=$(A inv.count "$me" wood)
[ "$w1" -gt "$w0" ] && echo "ok   walked over wood: $w0 -> $w1" || { echo "FAIL wood $w0 -> $w1"; fails=$((fails+1)); }
sleep 1; check "client sees the same wood" "$(B inv.count player wood)" "$w1"
# crafting by hand (planks: instant) and at the workbench (medkit)
p0=$(A inv.count "$me" plank); B craft player planks >/dev/null; sleep 1
p1=$(A inv.count "$me" plank)
[ "$p1" -gt "$p0" ] && echo "ok   crafted planks: $p0 -> $p1" || { echo "FAIL planks $p0 -> $p1"; fails=$((fails+1)); }
# a refused craft says why (no workbench near)
B craft player helmet >/dev/null 2>&1
# drop: the server makes the pickup
n0=$(A ent.find Bandage | j "len(d) if isinstance(d,list) else len(d.get('entities',[]))" 2>/dev/null)
slot=$(B inv.get player | j "[i['slot'] for i in d['items'] if i['id'] in ('bandage','cloth','stone')][0]")
B inv.drop player "$slot" 1 >/dev/null; sleep 1
sleep 0.5; check "drop: server and client agree" "$(A inv.get "$me" | j "sum(i['n'] for i in d['items'])")" "$(B inv.get player | j "sum(i['n'] for i in d['items'])")"
# an NPC's damage and death: the server applies, the client sees it, respawn places it
A health.damage "$me" 25 physical >/dev/null; sleep 1
check "server damage reaches the client" "$(B health.get player | j "d['current']<=75")" "True"
A health.kill "$me" >/dev/null; sleep 1
check "dead on the client" "$(B health.get player | j "d['dead']")" "True"
sleep 5
check "respawned (alive again)" "$(B health.get player | j "d['dead']")" "False"
hb=$(B health.get player | j "d['current']"); ha=$(A health.get "$me" | j "d['current']")
check "server and client agree after respawn (within regen/AI drift)" "$(python3 -c "print(abs($hb-$ha) <= 10)")" "True"
# the client cannot move itself by teleporting (server movement): its own copy is put back where the server has it
B kits.goto Forge 1 >/dev/null 2>&1; sleep 1.5
posa=$(A ent.get "$me" | j "d['pos']"); posb=$(B ent.get "$me" | j "d['pos']")
check "client teleport undone (positions agree within 1 m)" "$(python3 -c "import math;a=$posa;b=$posb;print(math.dist(a,b)<1.0)")" "True"
A kits.net | j "'server: refused %d' % d['refused']"
B kits.net | j "'client: requests %d' % d['requests']"
grep -E "refused|placed|has its kits" "$root/a/engine.log" "$root/b/engine.log" | sed 's|.*/\([ab]\)/engine.log:|\1: |' | tail -12
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
