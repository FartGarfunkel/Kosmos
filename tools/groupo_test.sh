#!/bin/bash
# tools/groupo_test.sh: ROADMAP group O on the sandbox project (port 8005, a client on 8006, net 27412):
#  1 Luau UI: ui.set (path and document forms, tables), ui.get, ui.on (DOM click on an element or inside it, an action
#    word with its arguments, focus as a document opens), ui.off, a handler that closes its own document, ui.emit
#  2 items.def's model/icon/file; physics.raycast ignore lists (an entity's capsule) and ignoreSelf
#  3 a Static body switched to Dynamic from Luau falls
#  4 a Static body moved by tween.to ends where the server has it on a client (a stop is said twice)
# Makes ui/zz_groupo.rml and scripts/zz_groupo_ray.lua in the sandbox and removes them.
cd "$(dirname "$0")/.."
export KOSMOS_PORT=8005; K=tools/kctl
P=projects/sandbox
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
L() { $K lua "$1" | python3 -c "import json,sys;t=sys.stdin.read().strip();
try: v=json.loads(t)
except Exception: v=t
print(v if isinstance(v,str) else t)"; }
cat > $P/ui/zz_groupo.rml <<'EOF'
<rml><head><title>groupo</title><style>body{width:100%;height:100%;font-family:Lato;font-size:24px;color:white;} button{display:block;width:200px;height:40px;}</style></head>
<body data-model="game" capture="true">
<p id="title">{{zz.title}}</p>
<input id="first" type="text" data-value="zz.name"/>
<button id="plain"><span id="inner">Plain</span></button>
<button id="buybtn" onclick="zzbuy sword 3">Buy</button>
<button id="closer">Close</button>
</body></rml>
EOF
cat > $P/scripts/zz_groupo_ray.lua <<'EOF'
-- a box that casts a ray down through itself: without ignoreSelf it hits itself, with it the ground
local R = {}
function R:start()
	local o = self.entity.worldPosition + self.entity.up * 0.05
	local a = physics.raycast(o, -self.entity.up, 20)
	local b = physics.raycast(o, -self.entity.up, 20, { ignoreSelf = true })
	ui.set("zz.ray", { self = a ~= nil and a.entity ~= nil and a.entity.id == self.entity.id, past = b ~= nil and (b.entity == nil or b.entity.id ~= self.entity.id) })
end
return R
EOF
U=~/.cache/kosmos-polishC/go; rm -rf $U
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
$K play >/dev/null; $K wait 40 >/dev/null

echo "1 Luau UI"
L 'G_log = {}
local function rec(ev) table.insert(G_log, ev.event .. ":" .. ev.id .. ":" .. ev.action .. ":" .. table.concat(ev.args, ",") .. ":" .. tostring(ev.player)) end
ui.on("zz_groupo.rml", "plain", "click", rec)
G_buy = ui.on("*", "*", "zzbuy", rec)
ui.on("ui/zz_groupo.rml", "first", "focus", rec)
ui.on("zz_groupo.rml", "closer", "click", function(ev) table.insert(G_log, "closing"); ui.close("ui/zz_groupo.rml") end)
ui.open("ui/zz_groupo.rml")
ui.set("ui/zz_groupo.rml", "zz.title", "Hello")
ui.set("zz.list", { 1, 2, 3 })
return 1' >/dev/null
$K wait 10 >/dev/null
ok "focus as the document opened" "$(L 'return G_log[1]')" "focus:first:::1"
ok "ui.set(doc, key, value) shows" "$($K ui.list >/dev/null; echo ok)$(L 'return ui.get("ui/zz_groupo.rml", "zz.title")')" "okHello"
ok "tables" "$(L 'return #ui.get("zz.list")')" "3"
$K ui.click inner >/dev/null; $K wait 4 >/dev/null
ok "a click inside an element is the element's" "$(L 'return G_log[2]')" "click:plain:::1"
$K ui.click buybtn >/dev/null; $K wait 4 >/dev/null
ok "an action word with its arguments" "$(L 'return G_log[3]')" "click:buybtn:zzbuy:sword,3:1"
L 'ui.off(G_buy); return 1' >/dev/null; $K ui.click buybtn >/dev/null; $K wait 4 >/dev/null
ok "ui.off" "$(L 'return #G_log')" "3"
L 'ui.emit("zzbuy", "axe"); G_buy2 = 0; return 1' >/dev/null
$K ui.click closer >/dev/null; $K wait 6 >/dev/null
ok "a handler closes its own document" "$(L 'return G_log[#G_log] .. " " .. tostring(ui.isOpen("ui/zz_groupo.rml"))')" "closing false"
L 'G_e = 0; ui.on("*", "*", "zzping", function(ev) G_e = ev.args[1] end); ui.emit("zzping", "7"); return 1' >/dev/null; $K wait 3 >/dev/null
ok "ui.emit reaches ui.on" "$(L 'return G_e')" "7"

echo "2 items.def, raycasts"
ok "items.def has model, icon, file" "$(L 'local d = items.def("coin"); return type(d.model) .. type(d.icon) .. tostring(d.file ~= "")')" "stringstringtrue"
ok "a ray from inside the player hits its capsule" "$(L 'local p = scene.player(); local h = physics.raycast(p.worldPosition + p.up * 0.9, -p.up, 5); return tostring(h ~= nil and h.entity ~= nil and h.entity.id == p.id)')" "true"
ok "ignore = { player }: past the capsule" "$(L 'local p = scene.player(); local h = physics.raycast(p.worldPosition + p.up * 0.9, -p.up, 5, { ignore = { p } }); return tostring(h ~= nil and (h.entity == nil or h.entity.id ~= p.id))')" "true"
B=$(L 'local p = scene.player(); local e = scene.create("ZzRay", vec3(0,0,0)); e.parent = p.parent; e.position = p.position + p.forward * 3 + p.up * 1; e:add("RigidBody", {motion = "Static", shape = "Box", size = vec3(0.4, 0.4, 0.4)}); return e.id')
$K wait 10 >/dev/null; $K script.attach $B scripts/zz_groupo_ray.lua >/dev/null
for i in $(seq 1 20); do [ "$(L 'return ui.get("zz.ray") ~= nil')" == "true" ] && break; $K wait 5 >/dev/null; done
ok "a script's ray without ignoreSelf hits its own box" "$(L 'return tostring(ui.get("zz.ray").self)')" "true"
ok "ignoreSelf: past it" "$(L 'return tostring(ui.get("zz.ray").past)')" "true"

echo "3 Static -> Dynamic at runtime"
C=$(L 'local p = scene.player(); local e = scene.create("ZzCrate", vec3(0,0,0)); e.parent = p.parent; e.position = p.position + p.up * 4 + p.forward * 2 - p.right * 2; e:add("RigidBody", {motion = "Static", shape = "Box", size = vec3(0.3,0.3,0.3)}); return e.id')
$K wait 30 >/dev/null
H0=$(L "local e = scene.get($C); return e.position:dot(scene.player().up)")
$K wait 20 >/dev/null
ok "Static: it stays" "$(L "return string.format('%.3f', scene.get($C).position:dot(scene.player().up) - $H0)")" "0.000"
L "scene.get($C):set('RigidBody.motion', 'Dynamic'); return 1" >/dev/null
for i in $(seq 1 30); do [ "$(L "return tostring($H0 - scene.get($C).position:dot(scene.player().up) > 2)")" == "true" ] && break; sleep 0.2; done   # (poll: frames run late under load)
ok "switched to Dynamic from Luau: it falls" "$(L "return tostring($H0 - scene.get($C).position:dot(scene.player().up) > 2)")" "true"

echo "4 a tween-moved Static body on a client"
$K net.host 27412 noupnp >/dev/null; $K wait 20 >/dev/null
for k in 1 2 3; do L "local p = scene.player(); local e = scene.create('ZzLift$k', vec3(0,0,0)); e.parent = p.parent; e.position = p.position + p.right * ($k * 2) + p.forward * 4; e:add('RigidBody', {motion = 'Static', shape = 'Box', size = vec3(0.5,0.1,0.5)}); return e.id" >/dev/null; done
UC=~/.cache/kosmos-polishC/go_c; rm -rf $UC
tools/headless.sh $UC --project sandbox --game --live-port 8006 &
KOSMOS_PORT=8006 timeout 120 $K wait-ready >/dev/null
KOSMOS_PORT=8006 $K net.join 127.0.0.1:27412 >/dev/null
for i in $(seq 1 60); do [ "$(KOSMOS_PORT=8006 $K ent.find ZzLift3 | python3 -c "import json,sys;print(json.load(sys.stdin)['count'])")" == "1" ] && break; sleep 0.5; done
sleep 2
for k in 1 2 3; do L "local e = scene.find('ZzLift$k'); tween.to(e, 'position', e.position + scene.player().up * 2.4, 1 + $k * 0.3, 'quadInOut'); return 1" >/dev/null; done
sleep 5
for k in 1 2 3; do
  S=$($K ent.find ZzLift$k | python3 -c "import json,sys;print(json.load(sys.stdin)['entities'][0]['id'])")
  CI=$(KOSMOS_PORT=8006 $K ent.find ZzLift$k | python3 -c "import json,sys;print(json.load(sys.stdin)['entities'][0]['id'])")
  SP=$($K ent.get $S | python3 -c "import json,sys;print(json.load(sys.stdin)['pos'])")
  CP=$(KOSMOS_PORT=8006 $K ent.get $CI | python3 -c "import json,sys;print(json.load(sys.stdin)['pos'])")
  ok "lift $k: the client has it where the server has it" "$(python3 -c "import math;print(math.dist($SP, $CP) < 0.02)")" "True"
done
KOSMOS_PORT=8006 $K quit >/dev/null
$K problems errors | python3 -c "import json,sys;d=json.load(sys.stdin);print('  problems: %d %s' % (d['errors'], [p['message'][:90] for p in d['problems']]))"
$K quit >/dev/null; sleep 2
rm -f $P/ui/zz_groupo.rml $P/scripts/zz_groupo_ray.lua
echo "$fails failure(s)"
exit $fails
