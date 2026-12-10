#!/bin/bash
# tools/twod_shapes_test.sh: 2D polygon colliders, one-way platforms (shapes and tiles), light occluders and shadows,
# on the sandbox2d project (port 8005; userdir, scenes and a tileset copy under ~/.cache/kosmos-polishC/tests).
cd ~/.cache/kosmos-worktrees/polishC
export KOSMOS_PORT=8005; K=tools/kctl
T=~/.cache/kosmos-polishC/tests; mkdir -p $T
U=~/.cache/kosmos-polishC/t2; rm -rf $U
tools/headless.sh $U --project sandbox2d --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
jq_() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
y() { $K ent.get $1 | jq_ "round(d['pos'][1], 2)"; }
$K time.fixed 60 >/dev/null
echo "1 polygons: convex parts, validity"
$K scene.new empty >/dev/null; $K wait 5 >/dev/null
L=$($K lua 'local L = scene.create("TL", vec3(-6, 4, 0)); L:add("Body2D", {type="Dynamic"}); L:add("Collider2D", {}); return L.id')
R=$($K shape2d.points $L '[[0,0],[2,0],[2,0.6],[0.6,0.6],[0.6,2],[0,2]]')
ok "L shape: simple" "$(echo "$R" | jq_ "d['simple']")" "True"
ok "L shape: 2 convex parts" "$(echo "$R" | jq_ "len(d['convexParts'])")" "2"
ok "shape is Polygon" "$($K ent.get $L Collider2D.shape)" "Polygon"
Z=$($K lua 'local z = scene.create("TZ", vec3(20, 20, 0)); z:add("Collider2D", {}); return z.id')
ok "bow tie: not simple" "$($K shape2d.points $Z '[[0,0],[1,1],[1,0],[0,1]]' | jq_ "d['simple']")" "False"
S=$($K lua 'local s = scene.create("TStar", vec3(30, 20, 0)); s:add("Collider2D", {}); return s.id')
STAR=$(python3 -c "import math;print([[round(math.cos(i*math.pi/6)*(1 if i%2==0 else 0.45),3), round(math.sin(i*math.pi/6)*(1 if i%2==0 else 0.45),3)] for i in range(12)])")
ok "12-point star: parts of <= 8 points, all convex" "$($K shape2d.points $S "$STAR" | jq_ "len(d['convexParts'])>1 and all(len(p)<=8 for p in d['convexParts'])")" "True"
echo "2 physics: the L rests upright on the ground; one-way platform"
$K lua '
local g = scene.create("TGround", vec3(0, 0, 0)); g:add("Collider2D", {shape="Box", size=vec3(12, 0.5, 0)})
local p = scene.create("TPlat", vec3(0, 3, 0)); p:add("Collider2D", {shape="Box", size=vec3(2, 0.15, 0), oneWay=true})
local up = scene.create("TUp", vec3(0, 1, 0)); up:add("Body2D", {type="Dynamic", velocity=vec3(0, 9, 0), fixedRotation=true}); up:add("Collider2D", {shape="Circle", size=vec3(0.3, 0, 0)})
local dn = scene.create("TDown", vec3(1, 6, 0)); dn:add("Body2D", {type="Dynamic", fixedRotation=true}); dn:add("Collider2D", {shape="Circle", size=vec3(0.3, 0, 0)})
local w = scene.create("TWallUp", vec3(-1.6, 1, 0)); w:add("Body2D", {type="Dynamic", velocity=vec3(0, 9, 0), fixedRotation=true}); w:add("Collider2D", {shape="Circle", size=vec3(0.3, 0, 0)})
local c = scene.create("TCeil", vec3(-1.6, 3, 0)); c:add("Collider2D", {shape="Box", size=vec3(0.5, 0.15, 0)})' >/dev/null
UP=$($K ent.find TUp | jq_ "d['entities'][0]['id']"); DN=$($K ent.find TDown | jq_ "d['entities'][0]['id']"); WU=$($K ent.find TWallUp | jq_ "d['entities'][0]['id']")
$K play >/dev/null; $K wait 200 >/dev/null
ok "L rests on the ground (y 0.5)" "$(y $L)" "0.5"
ok "L upright" "$($K ent.get $L | jq_ "abs(d['rot'][3]) < 0.02")" "True"
ok "from below: through the one-way platform, lands on top" "$(y $UP)" "3.45"
ok "from above: lands on it" "$(y $DN)" "3.45"
ok "a normal platform still blocks from below" "$(y $WU)" "0.8"
$K stop >/dev/null; $K wait 5 >/dev/null
echo "3 one-way tiles"
python3 - <<PY
import json
j=json.load(open('projects/sandbox2d/assets/tiles.tileset.json'))
for t in j['tiles']: t['oneWay']=True
j['image']='$PWD/projects/sandbox2d/assets/tiles.png'; j['normalImage']='$PWD/projects/sandbox2d/assets/tiles_n.png'
json.dump(j,open('$T/oneway.tileset.json','w'))
PY
TM=$($K lua "local m = scene.create('TTiles', vec3(10, 0, 0)); m:add('Tilemap', {tileset='$T/oneway.tileset.json'}); return m.id")
for x in 0 1 2 3; do $K tile.set $x 3 1 $TM >/dev/null; done
ok "tiles placed" "$($K tilemap.info $TM | jq_ "d.get('tiles', d.get('count'))")" "4"
$K lua 'local g = scene.create("TGround2", vec3(12, 0, 0)); g:add("Collider2D", {shape="Box", size=vec3(4, 0.5, 0)})
local up = scene.create("TUp2", vec3(12, 1, 0)); up:add("Body2D", {type="Dynamic", velocity=vec3(0, 9, 0), fixedRotation=true}); up:add("Collider2D", {shape="Circle", size=vec3(0.3, 0, 0)})' >/dev/null
UP2=$($K ent.find TUp2 | jq_ "d['entities'][0]['id']")
$K play >/dev/null; $K wait 200 >/dev/null
ok "one-way tile row (y 3..4): from below, lands on top" "$(y $UP2)" "4.3"
$K stop >/dev/null; $K wait 5 >/dev/null
echo "4 undo, save and load the points"
$K shape2d.points $L '[[0,0],[1,0],[0,1]]' >/dev/null; $K wait 2 >/dev/null
$K undo >/dev/null; $K wait 3 >/dev/null
ok "undo: the L again" "$($K shape2d.points $L | jq_ "len(d['points'])")" "6"
$K scene.save $T/shapes_scene.json >/dev/null; $K scene.open $T/shapes_scene.json >/dev/null; $K wait 8 >/dev/null
L2=$($K ent.find TL | jq_ "d['entities'][0]['id']")
ok "saved and loaded" "$($K shape2d.points $L2 | jq_ "d['points'][3]")" "[0.6000000238418579, 0.6000000238418579]"
ok "oneWay saved" "$($K ent.get $($K ent.find TPlat | jq_ "d['entities'][0]['id']") Collider2D.oneWay)" "true"
echo "5 shadows (sandbox2d's own scene)"
$K scene.switch 0 >/dev/null; $K wait 5 >/dev/null
$K lua 'scene.get(3).enabled = false; scene.get(2):set("Light2D.intensity", 0.15)
local l = scene.create("TLight", vec3(3.5, 3.5, 0)); l:add("Light2D", {type="Point", color=vec3(1, 0.85, 0.6), intensity=2.2, radius=9, shadows=false})
for _, id in ipairs({19, 20, 21, 22, 23, 24}) do scene.get(id):add("LightOccluder2D", {}) end' >/dev/null
LI=$($K ent.find TLight | jq_ "[e['id'] for e in d['entities'] if e['name']=='TLight'][0]")
$K cam2d.set 5 3 14 >/dev/null; $K select 0 >/dev/null; $K wait 10 >/dev/null
$K shot $T/shadow_off.png >/dev/null; sleep 4
$K ent.set $LI Light2D.shadows true >/dev/null; $K wait 10 >/dev/null
$K shot $T/shadow_on.png >/dev/null; sleep 4
ok "a shadowed light" "$($K twod.stats | jq_ "d['render']['shadowLights']")" "1"
ok "occluder edges (6 crates x 4)" "$($K twod.stats | jq_ "d['render']['occluderEdges']")" "24"
$K ent.set 15 Tilemap.occluder true >/dev/null; $K wait 10 >/dev/null
ok "the ground tilemap adds edges" "$($K twod.stats | jq_ "d['render']['occluderEdges'] > 24")" "True"
sleep 2
python3 - <<PY
from PIL import Image
import sys
a=Image.open('$T/shadow_off.png').convert('L'); b=Image.open('$T/shadow_on.png').convert('L')
w,h=a.size
# behind the crates, away from the light (right of them, on the ground): darker with shadows
box=(int(w*0.56),int(h*0.66),int(w*0.70),int(h*0.80))
ma=sum(a.crop(box).getdata())/((box[2]-box[0])*(box[3]-box[1])); mb=sum(b.crop(box).getdata())/((box[2]-box[0])*(box[3]-box[1]))
print('  shadow region luminance: off %.1f on %.1f' % (ma, mb))
sys.exit(0 if mb < ma * 0.8 else 1)
PY
if [ $? -eq 0 ]; then echo "  OK   the ground behind the crates is darker with shadows"; else echo "  FAIL shadow not visible"; fails=$((fails+1)); fi
$K problems errors | jq_ "'  problems: %d %s' % (d['errors'], [p['message'][:90] for p in d['problems']])"
[ -z "$KEEP" ] && $K quit >/dev/null
echo "$fails failure(s)"
exit $fails
