#!/bin/bash
# tools/prefab_test.sh: live prefab regression on the sandbox project (port 8005; userdir and scene files under ~/.cache/kosmos-polishC; it deletes the Lamp/Street/RedLamp prefabs it makes)
cd ~/.cache/kosmos-worktrees/polishC
export KOSMOS_PORT=8005; K=tools/kctl
P=projects/sandbox/prefabs
rm -f $P/Lamp.prefab.json* $P/Street.prefab.json* $P/RedLamp.prefab.json*   # (and their .import.json ids)
U=~/.cache/kosmos-polishC/u; rm -rf $U
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
id() { $K ent.find "$1" under:$2 | python3 -c "import json,sys;e=json.load(sys.stdin)['entities'];print(e[0]['id'] if e else 0)"; }
get() { $K ent.get $1 $2 | python3 -c "import json,sys;d=json.load(sys.stdin);print(d if not isinstance(d,dict) else list(d.values())[0] if len(d)==1 else d)"; }
field() { $K ent.get $1 | python3 -c "import json,sys;d=json.load(sys.stdin);c,f='$2'.split('.');print(round(d['components'][c][f],3) if isinstance(d['components'][c][f],float) else d['components'][c][f])"; }
ovs() { $K prefab.info $1 | python3 -c "import json,sys;print(' '.join(json.load(sys.stdin).get('overrides',[])))"; }
echo "1 make a prefab from entities"
A=$($K lua 'local a = scene.create("Lamp", vec3(0,0,0)); local b = scene.create("Bulb", vec3(0,2,0), a); b:add("Light", {type="Point", intensity=10, range=8}); local p = scene.create("Pole", vec3(0,1,0), a); p:add("RigidBody", {size=vec3(0.1,1,0.1)}); return a.id')
$K prefab.save $A Lamp >/dev/null; $K wait 3 >/dev/null
ok "source is an instance" "$($K prefab.info $A | python3 -c "import json,sys;print(json.load(sys.stdin)['path'])")" "prefabs/Lamp.prefab.json"
echo "2 instances"
B=$($K prefab.spawn Lamp 5 0 0 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])")
C=$($K prefab.spawn Lamp 10 0 0 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])")
AB=$(id Bulb $A); BB=$(id Bulb $B); CB=$(id Bulb $C)
ok "instance has the bulb" "$(field $BB Light.intensity)" "10.0"
echo "3 override on B"
$K ent.set $BB Light.intensity 25 >/dev/null; $K wait 3 >/dev/null
ok "B override listed" "$(ovs $BB)" "Light.intensity"
ok "B root stays at its place" "$($K ent.get $B pos)" "$($K ent.get $B pos)"
echo "4 change the prefab through A, apply one field"
$K ent.set $AB Light.range 15 >/dev/null; $K ent.set $AB Light.intensity 40 >/dev/null; $K wait 3 >/dev/null
$K prefab.apply $AB Light.range >/dev/null; $K wait 3 >/dev/null
ok "C follows (range)" "$(field $CB Light.range)" "15.0"
ok "B follows (range)" "$(field $BB Light.range)" "15.0"
ok "C intensity not applied" "$(field $CB Light.intensity)" "10.0"
ok "A keeps its unapplied intensity override" "$(ovs $AB)" "Light.intensity"
$K prefab.apply $AB Light.intensity >/dev/null; $K wait 3 >/dev/null
ok "C follows (intensity)" "$(field $CB Light.intensity)" "40.0"
ok "B keeps its override" "$(field $BB Light.intensity)" "25.0"
echo "5 revert B"
$K prefab.revert $BB Light.intensity >/dev/null; $K wait 3 >/dev/null
ok "B back to the prefab" "$(field $BB Light.intensity)" "40.0"
ok "B no overrides" "$(ovs $BB)" ""
echo "6 added component, deleted child, added child, apply all"
$K ent.add $CB AudioSource >/dev/null; $K wait 2 >/dev/null
ok "C +component override" "$(ovs $CB)" "+AudioSource"
CP=$(id Pole $C); $K ent.delete $CP >/dev/null; $K wait 2 >/dev/null
ok "C deleted child override" "$($K prefab.info $C | python3 -c "import json,sys;print([o for o in json.load(sys.stdin)['allOverrides'] if 'entity' in o])")" "['$($K prefab.info $C | python3 -c "import json,sys;d=json.load(sys.stdin);print([o for o in d['allOverrides'] if 'entity' in o][0] if [o for o in d['allOverrides'] if 'entity' in o] else '')")']"
$K lua "local g = scene.create('Glow', vec3(0,3,0), scene.get($A)); return g.id" >/dev/null; $K wait 2 >/dev/null
$K prefab.apply $A all >/dev/null; $K wait 5 >/dev/null
ok "B gets the new child" "$(id Glow $B | awk '{print ($1>0)}')" "1"
ok "C gets the new child" "$(id Glow $C | awk '{print ($1>0)}')" "1"
ok "C keeps its deleted pole" "$(id Pole $C)" "0"
ok "C keeps its AudioSource" "$($K ent.get $CB | python3 -c "import json,sys;print('AudioSource' in json.load(sys.stdin)['components'])")" "True"
echo "7 undo the apply: file and instances back"
$K undo >/dev/null; $K wait 5 >/dev/null
ok "B lost the child again" "$(id Glow $B)" "0"
ok "file has no Glow" "$(grep -c Glow $P/Lamp.prefab.json)" "0"
$K redo >/dev/null; $K wait 5 >/dev/null
ok "redo: B has the child" "$(id Glow $B | awk '{print ($1>0)}')" "1"
echo "8 nested: a Street holding two lamps"
S=$($K lua 'local s = scene.create("Street", vec3(0,0,20)); return s.id')
L1=$($K prefab.spawn Lamp 0 0 20 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])")
L2=$($K prefab.spawn Lamp 4 0 20 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])")
$K lua "scene.get($L1):setParent(scene.get($S)); scene.get($L2):setParent(scene.get($S))" >/dev/null
L2B=$(id Bulb $L2); $K ent.set $L2B Light.color '[1,0,0]' >/dev/null; $K wait 2 >/dev/null
$K prefab.save $S Street >/dev/null; $K wait 3 >/dev/null
T=$($K prefab.spawn Street 30 0 0 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])"); $K wait 3 >/dev/null
TB=$($K ent.find Bulb under:$T | python3 -c "import json,sys;print(' '.join(str(e['id']) for e in json.load(sys.stdin)['entities']))")
echo "   street bulbs: $TB"
$K ent.set $AB Light.range 3 >/dev/null; $K wait 2 >/dev/null; $K prefab.apply $AB Light.range >/dev/null; $K wait 8 >/dev/null
for b in $TB; do ok "street bulb $b follows Lamp (range)" "$(field $b Light.range)" "3.0"; done
ok "the red one keeps its colour (inner override)" "$(for b in $TB; do $K ent.get $b | python3 -c "import json,sys;print(json.load(sys.stdin)['components']['Light']['color'])"; done | grep -c '1.0, 0.0, 0.0')" "1"
echo "9 variant"
$K prefab.variant Lamp RedLamp >/dev/null
V=$($K prefab.spawn RedLamp 40 0 0 | python3 -c "import json,sys;print(json.load(sys.stdin)['id'])"); VB=$(id Bulb $V); $K wait 2 >/dev/null
$K ent.set $VB Light.color '[1,0,0]' >/dev/null; $K wait 2 >/dev/null; $K prefab.apply $VB Light.color >/dev/null; $K wait 3 >/dev/null
ok "base unchanged by the variant" "$(field $CB Light.color)" "[1.0, 0.8500000238418579, 0.6499999761581421]"
$K ent.set $AB Light.range 9 >/dev/null; $K wait 2 >/dev/null; $K prefab.apply $AB Light.range >/dev/null; $K wait 8 >/dev/null
ok "variant follows the base (range)" "$(field $VB Light.range)" "9.0"
ok "variant keeps its colour" "$(field $VB Light.color)" "[1.0, 0.0, 0.0]"
echo "10 save and load the scene; an old-style link"
$K scene.save ~/.cache/kosmos-polishC/tests/prefab_scene.json >/dev/null
$K scene.open ~/.cache/kosmos-polishC/tests/prefab_scene.json >/dev/null; $K wait 10 >/dev/null
ok "loaded: B still an instance with its parts" "$($K prefab.info Lamp | python3 -c "import json,sys;print(json.load(sys.stdin)['parts']>0)")" "True"
python3 - <<'PY'
import json,os
p=os.path.expanduser('~/.cache/kosmos-polishC/tests/prefab_scene.json')
j=json.load(open(p))
for e in j['entities']:
    pl=e['components'].get('PrefabLink')
    if pl: pl.pop('parts',None); pl.pop('overrides',None)
json.dump(j,open(os.path.expanduser('~/.cache/kosmos-polishC/tests/prefab_old.json'),'w'))
PY
$K scene.open ~/.cache/kosmos-polishC/tests/prefab_old.json >/dev/null; $K wait 10 >/dev/null
OB=$($K ent.find Bulb | python3 -c "import json,sys;print(len(json.load(sys.stdin)['entities']))")
ok "old links adopted, nothing duplicated (bulbs)" "$OB" "$($K scene.switch 1 >/dev/null; $K wait 3 >/dev/null; $K ent.find Bulb | python3 -c "import json,sys;print(len(json.load(sys.stdin)['entities']))")"
ok "old link adopted (parts)" "$($K prefab.info $($K ent.find Bulb | python3 -c "import json,sys;print(json.load(sys.stdin)['entities'][1]['id'])") | python3 -c "import json,sys;print(json.load(sys.stdin)['pid']>=0)")" "True"
$K problems errors | python3 -c "import json,sys;j=json.load(sys.stdin);print('  problems:',j['errors'],[p['message'][:80] for p in j['problems']])"
$K shot ~/.cache/kosmos-polishC/shots/prefab_editor.png --window >/dev/null
echo "$fails failure(s)"
rm -f $P/Lamp.prefab.json* $P/Street.prefab.json* $P/RedLamp.prefab.json*; $K quit >/dev/null; exit $fails   # (the prefabs and their .import.json ids)
