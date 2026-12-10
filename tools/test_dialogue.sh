#!/usr/bin/env bash
# test_dialogue.sh: dialogue and quests, offline and over the network (the server walks the dialogue, the client sees
# and chooses), saved in a save game; the visual novel scene. Sandbox's kits scene (Mira, data/dialogue/villager.json,
# data/quests/errand.json).
#   tools/test_dialogue.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27433}"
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
echo "--- offline"
A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
A kits.goto Mira 1.5 >/dev/null; sleep 0.5
A interact.do Mira >/dev/null; sleep 0.3
check "the box opens with Mira's line" "$(A dialogue.view | j "d['speaker']+'|'+str(d['open'])")" "Mira|True"
check "only the choices that apply (no quest yet: help, goodbye)" "$(A dialogue.view | j "len(d['choices'])")" "2"
sleep 2; check "typewriter: the line types out" "$(A dialogue.view | j "d['typed']>10")" "True"
A dialogue.choose 0 >/dev/null; sleep 0.2; A dialogue.choose 0 >/dev/null; sleep 0.6
check "quest started from a choice" "$(A quest.log | j "d['raw']['quests']['errand']['state']")" "active"
check "collect objective met at once (3 wood held): stage 2" "$(A quest.log | j "d['raw']['quests']['errand']['stage']")" "1"
check "flag set" "$(A flag player met_mira)" "true"
check "a marker over Mira" "$(A quest.log | j "len(d['markers'])")" "1"
A interact.do Mira >/dev/null; sleep 0.3
c=$(A dialogue.view | j "[c['text'] for c in d['choices']].index('I brought the wood.')")
A dialogue.choose "$c" >/dev/null; sleep 0.3; A dialogue.choose 0 >/dev/null; sleep 0.5
check "quest done" "$(A quest.log | j "d['raw']['quests']['errand']['state']")" "done"
check "reward: 10 coins" "$(A inv.count player coin)" "10"
check "wood taken" "$(A inv.count player wood)" "0"
check "journal kept" "$(A quest.log | j "len(d['journal'])>=3")" "True"
A save.game qtest >/dev/null; sleep 2
A quest.fail player errand >/dev/null; A flag player met_mira null >/dev/null
A save.load qtest >/dev/null; sleep 3
check "save game keeps quests" "$(A quest.log | j "d['raw']['quests']['errand']['state']")" "done"
check "save game keeps flags" "$(A flag player met_mira)" "true"
A quest.open >/dev/null; sleep 0.3; A shot "$root/questlog.png" >/dev/null; A quest.open >/dev/null
echo "--- network: the server walks it, the client chooses"
A stop >/dev/null 2>&1; A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
A net.host "$np" noupnp >/dev/null
B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
me=$(B kits.status | j "d['players'][0]['entity']")
sleep 1; A admin.tp 1 Mira 1.5 >/dev/null; sleep 1
B interact.do Mira >/dev/null; sleep 1
check "client sees the box (from the server)" "$(B dialogue.view | j "d['speaker']+'|'+str(d['open'])")" "Mira|True"
B dialogue.choose 0 >/dev/null; sleep 0.6; B dialogue.choose 0 >/dev/null; sleep 1
check "server started the client's quest" "$(A quest.log "$me" | j "d['raw']['quests']['errand']['state']")" "active"
check "client's quest log (replicated)" "$(B quest.log | j "d['raw']['quests']['errand']['stage']")" "1"
B quest.complete player errand >/dev/null 2>&1; B flag player helped_mira true >/dev/null 2>&1; sleep 1
check "client may not complete quests or set flags itself" "$(A quest.log "$me" | j "d['raw']['quests']['errand']['state']+'|'+str(d['raw'].get('flags',{}).get('helped_mira'))")" "active|None"
B interact.do Mira >/dev/null; sleep 1
c=$(B dialogue.view | j "[c['text'] for c in d['choices']].index('I brought the wood.')")
B dialogue.choose "$c" >/dev/null; sleep 0.6; B dialogue.choose 0 >/dev/null; sleep 1
check "client's quest done on the server" "$(A quest.log "$me" | j "d['raw']['quests']['errand']['state']")" "done"
check "client got its reward" "$(B inv.count player coin)" "10"
check "client's box closed" "$(B dialogue.view | j "d['open']")" "False"
echo "--- visual novel scene"
B net.leave >/dev/null; A net.leave >/dev/null; A stop >/dev/null 2>&1; sleep 1
A scene.load "$here/projects/sandbox/scenes/vn.json" >/dev/null; A play >/dev/null; sleep 1.5
check "the story starts by itself, with a background" "$(A dialogue.view | j "str(d['open'])+'|'+d['bg']")" "True|images/emblem.png"
A dialogue.choose 0 >/dev/null; sleep 0.3
A dialogue.choose 1 >/dev/null; sleep 0.3
check "a route chosen" "$(A flag player vn_route)" "pier"
A shot "$root/vn.png" >/dev/null
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
