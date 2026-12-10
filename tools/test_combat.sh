#!/usr/bin/env bash
# test_combat.sh: the combat and weapons kit. Offline: magazine, reload, dry fire, shotgun pellets, rockets, melee
# combos, block/parry/dodge, posture stagger. Network: a client's shots are decided by the server (rate, ammo), traced
# rewound to what the client saw (a moving target under 200 ms of lag), its magazine replicated; melee by a client.
#   tools/test_combat.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27434}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
hp() { $1 health.get "$2" | j "round(d['current'],1)"; }
center() { $1 ent.get "$2" | j "' '.join(str(x) for x in [d['pos'][0], d['pos'][1]+${3:-1.0}, d['pos'][2]])"; }
rm -rf "$root"; mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
"$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
sleep 2; A wait-ready >/dev/null; B wait-ready >/dev/null
A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
for g in "Guard 1" "Guard 2" "Guard 3"; do A ent.set "$g" Brain.enabled false >/dev/null; A ent.set "$g" Health.max 1000 >/dev/null; A ent.set "$g" Health.current 1000 >/dev/null; done
echo "--- guns (offline)"
A weapon.give player pistol 24 >/dev/null
check "pistol armed, loaded" "$(A combat.status | j "'%s %d/%d' % (d['gun'], d['mag'], d['reserve'])")" "True 12/24"
A kits.goto "Guard 1" 6 >/dev/null; sleep 0.5
g0=$(hp A "Guard 1")
A weapon.fire player 3 $(center A "Guard 1" 0.9) >/dev/null; sleep 0.3
g1=$(hp A "Guard 1")
check "3 shots hit the guard (18 each, zone-scaled)" "$(python3 -c "print($g0-$g1 >= 40)")" "True"
check "magazine 9" "$(A combat.status | j "d['mag']")" "9"
A weapon.reload >/dev/null; sleep 0.4
check "reloading" "$(A combat.status | j "d['reloading']")" "True"
sleep 1.3
check "reloaded from the inventory: 12 / 21" "$(A combat.status | j "'%d/%d' % (d['mag'], d['reserve'])")" "12/21"
A weapon.fire player 12 $(center A "Guard 1" 0.9) >/dev/null
check "empty after 12" "$(A combat.status | j "d['mag']")" "0"
A weapon.fire player 1 >/dev/null; sleep 0.2
check "dry fire starts a reload" "$(A combat.status | j "d['reloading']")" "True"
sleep 1.6
A weapon.give player shotgun 6 >/dev/null; A kits.goto "Guard 2" 4 >/dev/null; sleep 0.4
s0=$(hp A "Guard 2"); A weapon.fire player 1 $(center A "Guard 2" 0.9) >/dev/null; sleep 0.2; s1=$(hp A "Guard 2")
check "shotgun: pellets land (most of 64)" "$(python3 -c "print($s0-$s1 >= 30)")" "True"
A weapon.give player rocket_launcher 2 >/dev/null; A kits.goto "Guard 3" 10 >/dev/null; sleep 0.4
r0=$(hp A "Guard 3"); A weapon.fire player 1 $(center A "Guard 3" 0.9) >/dev/null; sleep 1.0; r1=$(hp A "Guard 3")
check "rocket: flies, bursts, hurts" "$(python3 -c "print($r0-$r1 >= 30)")" "True"
echo "--- melee (offline)"
A weapon.give player sword >/dev/null; A kits.goto "Guard 1" 1.3 >/dev/null; sleep 0.4
m0=$(hp A "Guard 1")
A combat.attack >/dev/null; n1=$(A combat.status | j "d['move']"); st=$(A combat.status | j "d['stamina'] < 100"); sleep 0.3; A combat.attack >/dev/null
for i in 1 2 3 4 5 6 7 8; do sleep 0.08; n2=$(A combat.status | j "d['move']"); [ "$n2" = "sword_2" ] && break; done   # (hit stop holds a blow's clock a moment)
A combat.attack >/dev/null; sleep 0.9
m1=$(hp A "Guard 1")
echo "     combo moves seen: $n1, $n2"
check "combo: sword_1 then sword_2" "$n1 $n2" "sword_1 sword_2"
check "the blows landed" "$(python3 -c "print($m0-$m1 >= 25)")" "True"
check "stamina spent" "$st" "True"
g=$(A ent.find "Guard 1" | j "d['entities'][0]['id']")
sleep 2
A batch combat.block player on ";" health.damage player 20 physical "$g" >/dev/null   # (one frame: inside the parry window)
check "parry: raised just now, nothing taken" "$(hp A player)" "100.0"
sleep 0.4; A health.damage player 20 physical "$g" >/dev/null
check "block: 35% taken" "$(hp A player)" "93.0"
A combat.block player off >/dev/null; A combat.dodge >/dev/null; A health.damage player 20 physical "$g" >/dev/null
check "dodge: untouchable" "$(hp A player)" "93.0"
A ent.add "Guard 2" Combatant >/dev/null; A kits.goto "Guard 2" 1.3 >/dev/null; sleep 2.5
p2=0
for i in 1 2 3 4 5 6; do A combat.attack >/dev/null; sleep 0.45; p=$(A combat.status "Guard 2" | j "int(d['posture'] > 0 or d['staggered'] > 0)"); p2=$((p2 + p)); done
check "posture: the guard's posture fills (or it reels)" "$([ $p2 -gt 0 ] && echo True || echo False)" "True"
echo "--- network: the server decides, rewound to what the client saw"
A stop >/dev/null 2>&1; A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
for g in "Guard 1" "Guard 2" "Guard 3"; do A ent.set "$g" Brain.enabled false >/dev/null; A ent.set "$g" Health.max 1000 >/dev/null; A ent.set "$g" Health.current 1000 >/dev/null; done
A net.host "$np" noupnp >/dev/null; B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
me=$(B kits.status | j "d['players'][0]['entity']")
A weapon.give "$me" rifle 60 >/dev/null; sleep 1
check "client's rifle (from the server)" "$(B combat.status | j "'%s %d/%d' % (d['gun'], d['mag'], d['reserve'])")" "True 30/60"
A admin.tp 1 "Guard 1" 8 >/dev/null; sleep 1.5
c0=$(hp A "Guard 1"); at=$(center B "Guard 1" 0.9)
for i in 1 2 3 4 5; do B weapon.fire player 1 $at >/dev/null; sleep 0.15; done; sleep 1; c1=$(hp A "Guard 1")
check "client's shots hurt on the server" "$(python3 -c "print($c0-$c1 >= 30)")" "True"
check "server's magazine, replicated" "$(A combat.status "$me" | j "d['mag']")|$(B combat.status | j "d['mag']")" "25|25"
B weapon.fire player 30 $(center B "Guard 1" 0.9) >/dev/null; sleep 1
echo "     30 shots at once from the client: the server took $((25 - $(A combat.status "$me" | j "d['mag']"))) (rifle 10/s)"
check "server holds the client to the fire rate" "$(A combat.status "$me" | j "d['mag'] > 0")" "True"
# a moving target under lag: the host walks sideways, the client (200 ms + interpolation behind) shoots where it sees it
A weapon.debug on >/dev/null; A health.revive player >/dev/null
B net.sim 200 0 0 >/dev/null; A ent.set "$me" Health.current 100 >/dev/null; sleep 1
hostId=$(A kits.status | j "d['players'][0]['entity']"); echo "     host player $hostId: $(A health.get "$hostId" | head -c 120)"
h0=$(hp A "$hostId")
A input.key D 2000 >/dev/null &
walker=$!
sleep 1.0
seen=$(center B "$hostId" 0.0); now=$(center A "$hostId" 0.0)
B weapon.fire player 1 "$hostId" >/dev/null; sleep 1.2
h1=$(hp A "$hostId")
echo "     host where the client saw it: $seen; where it was: $now"
check "lag compensation: the shot at what the client saw hits" "$(python3 -c "print($h1 < $h0)")" "True"
wait $walker
B net.sim 0 0 0 >/dev/null
# melee by a client: its press is the server's move
A weapon.give "$me" sword >/dev/null; A admin.tp 1 "Guard 2" 1.3 >/dev/null; sleep 1.5
B kits.face "Guard 2" >/dev/null; sleep 0.6; k0=$(hp A "Guard 2"); B combat.attack >/dev/null; sleep 0.7; k1=$(hp A "Guard 2")
check "client's melee hits on the server" "$(python3 -c "print($k0-$k1 >= 10)")" "True"
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
