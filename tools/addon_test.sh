#!/bin/bash
# tools/addon_test.sh: project add-ons on the sandbox project (port 8005): the template, enabling, a Luau component
# (fields, Inspector values, running while playing, hot reload), an add-on behaviour, tool and autoload, disabling
# (nothing runs, data kept). Makes projects/sandbox/addons/bobbing and removes it; project.json is restored.
cd ~/.cache/kosmos-worktrees/polishC
export KOSMOS_PORT=8005; K=tools/kctl
P=projects/sandbox
T=~/.cache/kosmos-polishC/tests; mkdir -p $T
cp $P/project.json $T/project.json.bak
rm -rf $P/addons/bobbing
U=~/.cache/kosmos-polishC/a; rm -rf $U
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
jq_() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
y() { $K ent.get $1 | jq_ "round(d['pos'][1], 3)"; }
echo "1 a new add-on from the template: off until enabled"
ok "made" "$($K addon.new bobbing | jq_ "d.get('created')")" "addons/bobbing"
ok "listed, off" "$($K addon.list | jq_ "[(a['id'], a['enabled'], len(a['components']), len(a['scripts']), len(a['tools'])) for a in d]")" "[('bobbing', False, 1, 1, 1)]"
$K wait 70 >/dev/null
ok "its component type is known but not offered" "$($K addon.components | jq_ "[(c['component'], c['enabled']) for c in d]")" "[('Bobbing', False)]"
echo "2 enabled"
ok "enable" "$($K addon.enable bobbing | jq_ "d['enabled']")" "True"
ok "project.json lists it" "$(python3 -c "import json;print(json.load(open('$P/project.json')).get('addons'))")" "['bobbing']"
$K wait 70 >/dev/null
ok "component offered, fields from props" "$($K addon.components | jq_ "[(c['component'], c['enabled'], sorted(f['name'] for f in c['fields'])) for c in d]")" "[('Bobbing', True, ['active', 'height', 'speed'])]"
E=$($K lua 'local e = scene.create("Bobber", vec3(0, 40, 0)); return e.id')
$K ent.add $E Bobbing >/dev/null
ok "added; default height" "$($K ent.get $E Bobbing.height)" "0.5"
$K ent.set $E Bobbing.height 2 >/dev/null
ok "a field set like any other" "$($K ent.get $E Bobbing.height)" "2.0"
ok "scripts read it" "$($K lua "return scene.get($E):get('Bobbing.height')")" "2"
ok "the add-on's behaviour is offered" "$($K script.attach $E addons/bobbing/scripts/bobbing_spin.lua | jq_ "'error' not in d or not d['error']")" "True"
ok "the add-on's tool is listed" "$($K script.tools | jq_ "any('Bobbing' in t['name'] for t in d)")" "True"
echo "3 playing: the component runs on its entity"
Y0=$(y $E)
$K play >/dev/null; $K wait 20 >/dev/null; A=$(y $E); $K wait 13 >/dev/null; B=$(y $E)
ok "it moves" "$(python3 -c "print(abs($A - $B) > 0.01 or abs($A - $Y0) > 0.01)")" "True"
ok "within its height" "$(python3 -c "print(abs($A - $Y0) <= 2.01 and abs($B - $Y0) <= 2.01)")" "True"
ok "the spin behaviour runs" "$($K ent.get $E | jq_ "abs(d['rot'][2]) > 0.01 or abs(d['rot'][0] - 1) > 0.001")" "True"
$K ent.set $E Bobbing.active false >/dev/null; $K wait 5 >/dev/null; C=$(y $E); $K wait 10 >/dev/null; D=$(y $E)
ok "the Inspector's change reaches the script (stops)" "$C" "$D"
$K stop >/dev/null; $K wait 5 >/dev/null
ok "stop restores the scene" "$(y $E)" "$Y0"
echo "4 hot reload: a new prop becomes a field, values kept"
sed -i 's/props = { height = 0.5, speed = 1.0, active = true },/props = { height = 0.5, speed = 1.0, active = true, phase = 0.25 },/' $P/addons/bobbing/components/bobbing.lua
for i in $(seq 1 20); do   # (types are checked once a second: slower under load)
  $K addon.components | grep -q '"phase"' && break; sleep 0.5
done
ok "new field" "$($K addon.components | jq_ "sorted(f['name'] for f in d[0]['fields'])")" "['active', 'height', 'phase', 'speed']"
ok "old value kept" "$($K ent.get $E Bobbing.height)" "2.0"
ok "new default" "$($K ent.get $E Bobbing.phase)" "0.25"
echo "5 disabled: nothing of it runs, the data stays"
$K addon.enable bobbing off >/dev/null; $K wait 70 >/dev/null
ok "not offered" "$($K addon.components | jq_ "d[0]['enabled']")" "False"
ok "the component's data stays" "$($K ent.get $E Bobbing.height)" "2.0"
$K play >/dev/null; $K wait 30 >/dev/null
ok "does not run" "$(y $E)" "$Y0"
ok "the tool is gone" "$($K script.tools | jq_ "any('Bobbing' in t['name'] for t in d)")" "False"
$K stop >/dev/null; $K wait 5 >/dev/null
$K scene.save $T/addon_scene.json >/dev/null; $K scene.open $T/addon_scene.json >/dev/null; $K wait 10 >/dev/null
E2=$($K ent.find Bobber | jq_ "d['entities'][0]['id']")
ok "saved and loaded while off: kept" "$($K ent.get $E2 Bobbing.height)" "2.0"
$K quit >/dev/null; sleep 3
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
$K scene.open $T/addon_scene.json >/dev/null; $K wait 10 >/dev/null
E3=$($K ent.find Bobber | jq_ "d['entities'][0]['id']")
ok "after a restart (types known before the scene loads): kept" "$($K ent.get $E3 Bobbing.height)" "2.0"
$K problems errors | jq_ "'  problems: %d %s' % (d['errors'], [p['message'][:90] for p in d['problems']])"
[ -z "$KEEP" ] && $K quit >/dev/null
sleep 2
rm -rf $P/addons/bobbing; rmdir $P/addons 2>/dev/null
cp $T/project.json.bak $P/project.json
echo "$fails failure(s)"
exit $fails
