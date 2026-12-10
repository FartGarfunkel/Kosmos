#!/usr/bin/env bash
# test_melee.sh: (polishD) the physical blade, shields, dismemberment and tool actions (kit_melee.cpp). Offline: a
# sword's sweep strikes a skinned fox's head bone (zone x1.75), a heavy cut takes a leg off (the body hides it, the leg
# falls as its own body) and the head (fatal); a raised shield stops a slash (the attacker recoils, nothing taken), a
# parry staggers, a blade lying along the face glances off once, a shot is stopped; a loose crate is knocked by the
# blade; an axe chops a tree but swings at a guard, a pickaxe mines a boulder and digs the ground. Network: a client's
# slash into a server guard's shield is blocked on the server (its swing rewound to what the client saw), a severed
# limb shows on the client.
#   tools/test_melee.sh <userdir-root> <live-a> <live-b> <net-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27436}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
hp() { $1 health.get "$2" | j "round(d['current'],1)"; }
evs() { $1 melee.log clear | j "' '.join(x['event'] for x in d if x['event'] not in ('attackStart',))"; }
rm -rf "$root"; mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
pidA=$!
"$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
pidB=$!
sleep 2; A wait-ready >/dev/null; B wait-ready >/dev/null
setup() {   # the kits scene, guards still and tough, a fox standing on the ground at (-10, -18)
  A scene.load "$here/projects/sandbox/scenes/kits.json" >/dev/null; A play >/dev/null; sleep 1
  for g in "Guard 1" "Guard 2" "Guard 3"; do A ent.set "$g" Brain.enabled false >/dev/null; done
  A kits.goto "Guard 1" 2 >/dev/null; sleep 1.5
  G=$(A physics.ray -10 0 -18 0 -1 0 20 | j "d['pos'][1]")
  A ent.create Fox Land MeshRenderer Animator Health Dismember Ragdoll >/dev/null
  A ent.set Fox MeshRenderer.model '"data/samples/Fox/Fox.gltf"' >/dev/null; A ent.set Fox pos "[-10, $G, -18]" >/dev/null; A ent.set Fox scale 0.012 >/dev/null
  # a still pose: its idle clip and the hit reactions (a struck part gives way for a moment) would move other bones
  # into the next test sweep's path (the blade rightly strikes whatever is there)
  A ent.set Fox Animator.playing false >/dev/null; A ent.set Fox Ragdoll.hitReactions false >/dev/null
  A weapon.give "Guard 1" sword >/dev/null
  for i in $(seq 1 40); do [ "$(A melee.bones Fox | j "len(d['bones'])")" = "21" ] && break; sleep 0.25; done   # (its model in, drawn once)
  sleep 0.5
}
y() { python3 -c "print($G + $1)"; }
# a sweep about a hilt next to a bone (its capsule's middle now): "dx dz" from the bone to the hilt, then the tip's
# start and end directions (x z): what melee.sweep takes
at() { A melee.bones Fox | python3 -c "
import json,sys; d=json.load(sys.stdin); b=[b for b in d['bones'] if b['bone']=='$1'][0]
c=[(b['a'][i]+b['b'][i])/2 for i in range(3)]; A=[c[0]+$2, c[1], c[2]+$3]; L=0.95
print(' '.join('%.4f'%v for v in A+[A[0]+L*$4, A[1], A[2]+L*$5]+[A[0]+L*$6, A[1], A[2]+L*$7]))"; }
setup
echo "--- the blade on bones (offline)"
A ent.set Fox Dismember.limbHealth 5 >/dev/null   # (not cut off yet)
hc=$(A melee.bones Fox | j "[ (b['a'][0]+b['b'][0])/2 for b in d['bones'] if b['bone']=='b_Head_05'][0]")
r=$(A melee.sweep "Guard 1" $(at b_Head_05 0 1.0 1 0 0 -1) 20)
check "a slash at the head strikes the head bone" "$(echo "$r" | j "d['hits'][0]['bone'] if d['hits'] else 'nothing'")" "b_Head_05"
check "the head zone's damage (20 x 1.75 x the sword's +50%)" "$(echo "$r" | j "round(d['hits'][0]['damage'],1)")" "52.5"
check "struck where the blade met it (within 0.25 m of the head)" "$(echo "$r" | j "abs(d['hits'][0]['point'][0] - ($hc)) < 0.25 or (d['hits'][0]['point'][0], $hc)")" "True"
A health.revive Fox >/dev/null; A ent.set Fox Dismember.limbHealth 0.3 >/dev/null; A melee.log clear >/dev/null
echo "--- dismemberment"
r=$(A melee.sweep "Guard 1" $(at b_LeftLeg02_016 0.92 0 0 1 -1 0) 40)
check "a low slash cuts the hind leg" "$(echo "$r" | j "d['hits'][0]['bone'] if d['hits'] else 'nothing'")" "b_LeftLeg02_016"
check "the leg is off (the body hides it and the foot)" "$(A melee.bones Fox | j "d['severed'] + ' ' + str(sorted(b['bone'] for b in d['bones'] if b['hidden']))")" \
  "b_LeftLeg02_016 ['b_LeftFoot01_017', 'b_LeftFoot02_018', 'b_LeftLeg02_016']"
check "the fox lives on three legs" "$(A health.get Fox | j "d['dead']")" "False"
check "the leg is its own body with the model" "$(A ent.list | j "[e['components'] for e in d if e['name'] in ('limb:b_LeftLeg02_016', 'mesh')]")" \
  "[['RigidBody'], ['MeshRenderer', 'Animator', 'SeveredLimb']]"
sleep 1.5
lp=$(A ent.get "limb:b_LeftLeg02_016" | j "' '.join(map(str, d['worldPos']))")
gy=$(set -- $lp; A physics.ray $1 $(python3 -c "print($2 + 0.5)") $3 0 -1 0 5 | j "d['pos'][1]")
check "the leg lies on the ground" "$(python3 -c "print(abs($(echo $lp | cut -d' ' -f2) - $gy) < 0.25)")" "True"
A melee.log clear >/dev/null; A melee.sweep "Guard 1" $(at b_Head_05 0 1.0 1 0 0 -1) 20 >/dev/null
check "the head off: severed (fatal), dead" "$(A melee.log clear | j "sorted(set(x['event'] for x in d if x['event'] in ('severed', 'died'))) + [x['args']['fatal'] for x in d if x['event'] == 'severed']")" "['died', 'severed', True]"
check "the fox is dead" "$(A health.get Fox | j "d['dead']")" "True"
echo "--- shields (offline)"
A weapon.give "Guard 2" shield >/dev/null
A weapon.give player sword >/dev/null; A kits.goto "Guard 2" 1.2 >/dev/null; sleep 0.5
A ent.set "Guard 2" Combatant.parryWindow 0.6 >/dev/null
A combat.face "Guard 2" player >/dev/null; A combat.block "Guard 2" on >/dev/null; A combat.attack player >/dev/null; sleep 0.6
check "a parry: the attacker reels" "$(evs A)" "staggered parried"
A ent.set "Guard 2" Combatant.parryWindow 0.18 >/dev/null; A combat.block "Guard 2" off >/dev/null; sleep 1.5
A combat.block "Guard 2" on >/dev/null; sleep 0.4; h0=$(hp A "Guard 2")
A combat.attack player >/dev/null; sleep 0.8
check "a slash into the raised shield is stopped, the attacker recoils" "$(evs A)" "staggered blocked"
check "nothing taken behind the shield" "$(hp A "Guard 2")" "$h0"
check "the block cost the defender stamina" "$(A combat.status "Guard 2" | j "d['stamina'] < 100")" "True"
sleep 1; A kits.goto "Guard 2" 1.6 >/dev/null; sleep 0.5; A combat.face "Guard 2" player >/dev/null; sleep 0.3
c0=$(A melee.shield "Guard 2" | j "' '.join(map(str, d['center']))")
args=$(A melee.shield "Guard 2" $c0 | python3 -c "
import json,sys,math; d=json.load(sys.stdin); c,r,u=d['center'],d['right'],d['up']; a=math.radians(40)
A=[c[i]-r[i]*0.6 for i in range(3)]; B=[A[i]+1.2*(r[i]*math.cos(a)-u[i]*math.sin(a)) for i in range(3)]; B2=[A[i]+1.2*r[i] for i in range(3)]
print(' '.join('%.4f'%x for x in A+B+B2))")
h0=$(hp A "Guard 2"); A melee.sweep player $args 20 >/dev/null
check "a blade lying along the face glances off (once)" "$(evs A)" "deflected"
check "nothing taken from the glance" "$(hp A "Guard 2")" "$h0"
A weapon.give player pistol 12 >/dev/null; sleep 0.3; h0=$(hp A "Guard 2")
A weapon.fire player 1 "Guard 2" >/dev/null; sleep 0.3
check "a shot into the raised shield is stopped" "$(evs A)|$(hp A "Guard 2")" "blocked|$h0"
check "the shield wears" "$(A ent.get "Guard 2" | j "d['components']['Equipment']['worn']['offhand'].get('wear', 0) > 0")" "True"
echo "--- loose things and tools (offline)"
A batch ent.create Crate Land ";" ent.add Crate RigidBody ";" ent.set Crate RigidBody.size '[0.25, 0.25, 0.25]' ";" ent.set Crate RigidBody.density 200 ";" ent.set Crate pos "[-6, $(A physics.ray -6 0 -26 0 -1 0 20 | j "d['pos'][1] + 0.3"), -26]" >/dev/null
A batch ent.create Tree Land ";" ent.add Tree RigidBody ";" ent.set Tree RigidBody.motion '"Static"' ";" ent.set Tree RigidBody.size '[0.3, 1.5, 0.3]' ";" ent.set Tree pos '[-6, -2.3, -24]' >/dev/null
A ent.tag Tree tree >/dev/null
A batch ent.create Boulder Land ";" ent.add Boulder RigidBody ";" ent.set Boulder RigidBody.motion '"Static"' ";" ent.set Boulder pos '[-3, -2.3, -24]' ";" ent.add Boulder Health >/dev/null
A ent.tag Boulder rock >/dev/null; A ent.set Boulder Health.destroyAfter -1 >/dev/null; sleep 1.5
A weapon.give player sword >/dev/null; A kits.goto Crate 0.9 >/dev/null; sleep 0.6
p0=$(A ent.get Crate | j "d['worldPos']"); A melee.log clear >/dev/null; A combat.attack player >/dev/null; sleep 0.8
check "the blade knocks a loose crate" "$(A melee.log | j "'bladeHit' in [x['event'] for x in d]")|$(A ent.get Crate | j "d['worldPos'] != $p0")" "True|True"
A weapon.give player woodaxe >/dev/null; A kits.goto Tree 1.1 >/dev/null; sleep 0.3; A kits.face -6 -1.9 -24 >/dev/null; sleep 0.4; A melee.log clear >/dev/null
A combat.attack player >/dev/null; sleep 1.0
check "an axe at a tree chops" "$(A melee.log clear | j "[(x['event'], x['args'].get('action'), x['args'].get('target')) for x in d if x['event'] == 'toolHit']")" "[('toolHit', 'chop', 'tree')]"
A kits.goto "Guard 3" 1.3 >/dev/null; sleep 0.6; h0=$(hp A "Guard 3")
A combat.attack player >/dev/null; sleep 1.0
check "the same axe at a guard swings and hurts" "$(evs A | tr ' ' '\n' | grep -c attackHit)|$(python3 -c "print($(hp A "Guard 3") < $h0)")" "1|True"
A weapon.give player pickaxe >/dev/null; A kits.goto Boulder 1.1 >/dev/null; sleep 0.6; b0=$(hp A Boulder)
A combat.attack player >/dev/null; sleep 1.0
check "a pickaxe mines the boulder (20 mining damage)" "$(A melee.log clear | j "[x['args'].get('action') for x in d if x['event'] == 'toolHit']")|$(python3 -c "print(round($b0 - $(hp A Boulder)))")" "['mine']|20"
g=$(A ent.get Player | j "' '.join(str(v) for v in [d['worldPos'][0] + 0.8, d['worldPos'][1] - 0.9, d['worldPos'][2] + 0.8])")
A kits.face $g >/dev/null; sleep 0.4; A combat.attack player >/dev/null; sleep 1.0
check "and digs the ground" "$(A melee.log clear | j "[(x['args'].get('target'), round(x['args'].get('dig'), 2)) for x in d if x['event'] == 'toolHit']")" "[('terrain', 0.35)]"
echo "--- network: the server sweeps"
A stop >/dev/null 2>&1; setup
A net.host "$np" noupnp >/dev/null; B net.join "127.0.0.1:$np" >/dev/null
for i in $(seq 1 30); do [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
me=$(B kits.status | j "d['players'][0]['entity']")
A melee.debug on >/dev/null; A weapon.give "Guard 2" shield >/dev/null; A weapon.give "$me" sword >/dev/null
A admin.tp 1 "Guard 2" 1.3 >/dev/null; sleep 1.5; B kits.face "Guard 2" >/dev/null; sleep 0.4
A combat.face "Guard 2" "$me" >/dev/null; A combat.block "Guard 2" on >/dev/null; sleep 0.4; A melee.log clear >/dev/null
k0=$(hp A "Guard 2"); B combat.attack >/dev/null; sleep 0.8
check "the client's slash meets the server guard's shield" "$(evs A)|$(hp A "Guard 2")" "staggered blocked|$k0"
check "its sweep was rewound to what the client saw" "$(grep -c "melee: .* peer [1-9]" "$root/a/engine.log" | awk '{print ($1 > 0)}')" "1"
echo "     server's cut: $(A melee.sweep "Guard 1" $(at b_LeftLeg02_016 0.92 0 0 1 -1 0) 40 | j "[h['bone'] for h in d['hits']]") (client fox: $(B ent.get Fox | j "d['id']"))"; sleep 1.5
check "the cut leg on the client: on its fox, its own piece there" "$(B ent.get Fox | j "d['components']['Dismember']['severed']")|$(B ent.list | j "len([e for e in d if e['name'] == 'limb:b_LeftLeg02_016'])")" "b_LeftLeg02_016|1"
lm=$(B ent.list | j "[e['id'] for e in d if e['name'] == 'mesh'][0]")
check "the client's piece: its frozen pose, only the leg drawn" "$(B ent.get $lm | j "len(d['components']['SeveredLimb']['pose'])")|$(B melee.bones $lm | j "sorted(b['bone'] for b in d['bones'] if not b['hidden'])")" \
  "26|['b_LeftFoot01_017', 'b_LeftFoot02_018', 'b_LeftLeg02_016']"
check "and hidden in the client's drawing" "$(B melee.bones Fox | j "sorted(b['bone'] for b in d['bones'] if b['hidden'])")" "['b_LeftFoot01_017', 'b_LeftFoot02_018', 'b_LeftLeg02_016']"
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
kill $pidA $pidB 2>/dev/null; wait $pidA $pidB 2>/dev/null
echo "failures: $fails"
exit $fails
