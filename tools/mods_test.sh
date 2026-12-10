#!/bin/bash
# tools/mods_test.sh: player mods in an EXPORTED sandbox (ports 8005, 8006, net 27410; everything under
# ~/.cache/kosmos-polishC/mods): pack the example mod from the editor, install it as a player (a .kmod in the user
# folder), enable it on the Mods page, it changes the game; the sandbox refuses a mod's reads outside its folder,
# engine commands and the network; conflicts / missing needs / file clashes are shown; a too-slow mod is stopped;
# a client missing the server's mod is told which.
cd ~/.cache/kosmos-worktrees/polishC
R=$PWD; K=$R/tools/kctl
B=~/.cache/kosmos-polishC/mods; rm -rf $B; mkdir -p $B
X=$B/export; S=$B/server; C=$B/client; E=$B/editor
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
jq_() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
game() {   # an exported game, its user folder, its live port (not --release: the live API drives it)
  (cd $X && KOSMOS_NO_UPNP=1 KOSMOS_STRICT_PORT=1 SDL_HINT_EGL_DEVICE=1 SDL_VIDEODRIVER=offscreen exec ./kosmos --game --project sandbox \
     --userdir $1 --live-port $2 --size 1600x900 > $1.log 2>&1) &
  KOSMOS_PORT=$2 timeout 120 $K wait-ready >/dev/null
}
echo "1 export the game; pack the example mod from the editor (Project > Export Mod)"
build/bin/kosmos --project sandbox --export $X --userdir $B/exp_ud > $B/export.log 2>&1
ok "exported" "$(test -x $X/kosmos && test -f $X/data.pak && echo yes)" "yes"
tools/headless.sh $E --project sandbox --live-port 8005 &
KOSMOS_PORT=8005 timeout 120 $K wait-ready >/dev/null
KMOD=$(KOSMOS_PORT=8005 $K mod.export moonboots $B | jq_ "d.get('file','')")
ok "packed" "$(basename $KMOD)" "moonboots-1.0.0.kmod"
KOSMOS_PORT=8005 $K quit >/dev/null; sleep 2
echo "2 the player installs it (a file in the user folder) and enables it on the Mods page"
mkdir -p $S/mods; cp $KMOD $S/mods/
game $S 8005
export KOSMOS_PORT=8005
ok "found, off" "$($K mods.list | jq_ "[(m['id'], m['enabled'], m['active']) for m in d['mods']]")" "[('moonboots', False, False)]"
ok "before: wood is wood" "$($K lua 'return items.def("wood").name')" "Wood"
SP0=$($K lua 'return stats.get(scene.player(), "speed", 1)')
$K shell.open mods >/dev/null; $K wait 10 >/dev/null
$K ui.click toggle_moonboots >/dev/null; $K wait 5 >/dev/null
$K shot $B/mods_page.png --window >/dev/null; sleep 2
$K ui.click apply >/dev/null; $K wait 30 >/dev/null
$K ui.click newgame >/dev/null; $K wait 10 >/dev/null   # (Apply starts the world again at the title: New game)
for i in $(seq 1 40); do   # the world starts again with the mod: its autoload, then the player's boots
  [ "$($K lua 'local p = scene.player(); return p ~= nil and items.count(p, "moon_boots") or 0' 2>/dev/null)" == "1" ] && break; sleep 0.5
done
ok "on and loaded" "$($K mods.list | jq_ "[(m['id'], m['enabled'], m['active']) for m in d['mods']]")" "[('moonboots', True, True)]"
ok "data merged: wood is moon wood" "$($K lua 'return items.def("wood").name')" "Moon wood"
ok "data merged: the rest of wood stays" "$($K lua 'return items.def("wood").stack')" "50"
ok "data added: a new item" "$($K lua 'return items.def("moon_boots").name')" "Moon boots"
ok "its autoload ran: the banner (its own UI document)" "$($K ent.find 'Moon boots banner' | jq_ "d['count']")" "1"
CR=$($K ent.find 'Moon crystal' | jq_ "d['entities'][0]['id'] if d['entities'] else 0")
ok "its Luau component is on the crystal" "$($K ent.get $CR Floaty.height)" "0.5"
Y1=$($K ent.get $CR | jq_ "d['pos'][1]"); sleep 1; Y2=$($K ent.get $CR | jq_ "d['pos'][1]")
ok "and runs (it floats)" "$(python3 -c "print($Y1 != $Y2)")" "True"
ok "the player got the boots, +40% speed" "$($K lua "local p = scene.player(); return items.count(p, 'moon_boots') .. ' ' .. string.format('%.2f', stats.get(p, 'speed', 1) / $SP0)")" "1 1.40"
ok "its save data (save/ under the user folder)" "$(cat $S/modsave/moonboots/starts.txt 2>/dev/null | grep -c '^[0-9]')" "1"
$K shot $B/modded_game.png --window >/dev/null; sleep 2
echo "3 the mod sandbox (a test mod probes it)"
$K quit >/dev/null; sleep 3
mkdir -p $S/mods/probe/autoload $S/mods/probe/data
cat > $S/mods/probe/mod.json <<'J'
{ "id": "probe", "name": "Probe", "version": "0.1", "game": "sandbox", "network": "client", "description": "Tests the sandbox" }
J
echo '{"secret": 1}' > $S/mods/probe/data/own.json
cat > $S/mods/probe/autoload/probe.lua <<'L'
local P = {}
local function try(label, f, ...)
  local ok, err = pcall(f, ...)
  print("PROBE " .. label .. " " .. (ok and "allowed" or "refused") .. " | " .. tostring(err))
end
function P:start()
  try("read-up", files.read, "../../project.json")
  try("read-abs", files.read, "/etc/passwd")
  try("read-own", files.read, "data/own.json")
  try("write-own", files.write, "data/own.json", "x")
  try("write-save", files.write, "save/probe.txt", "ok")
  try("run", run, "stats")
  try("http", http.get, "http://127.0.0.1:1/", function() end)
  print("PROBE project-file " .. tostring(files.read("project.json")))
end
return P
L
python3 - <<P
import json; p='$S/mods.json'; j=json.load(open(p)); j['enabled']=j['enabled']+['probe']; j['order']=j['order']+['probe']; json.dump(j,open(p,'w'))
P
game $S 8005; $K wait 60 >/dev/null
pr() { grep -o "PROBE $1 [a-z]*" $S.log | head -1 | awk '{print $3}'; }
ok "read outside its folder (..): refused" "$(pr read-up)" "refused"
ok "read an absolute path: refused" "$(pr read-abs)" "refused"
ok "read its own file: allowed" "$(pr read-own)" "allowed"
ok "write its own folder: refused" "$(pr write-own)" "refused"
ok "write its save data: allowed" "$(pr write-save)" "allowed"
ok "engine commands: refused" "$(pr run)" "refused"
ok "network (game does not allow it): refused" "$(pr http)" "refused"
ok "the game's project.json is not its file (nil)" "$(grep -o 'PROBE project-file [a-z]*' $S.log | head -1 | awk '{print $3}')" "nil"
grep "PROBE read-up" $S.log | head -1 | sed 's/^.*| /    message: /'
echo "4 problems on the page: conflicts, missing needs, files two mods replace; a too-slow mod is stopped"
$K quit >/dev/null; sleep 3
for m in rival needy clash1 clash2 slow; do mkdir -p $S/mods/$m/assets $S/mods/$m/autoload; done
echo '{"id":"rival","name":"Rival","version":"1","conflicts":["moonboots"],"network":"client"}' > $S/mods/rival/mod.json
echo '{"id":"needy","name":"Needy","version":"1","requires":["missing-lib@^2"],"network":"client"}' > $S/mods/needy/mod.json
echo '{"id":"clash1","name":"Clash one","version":"1","network":"client"}' > $S/mods/clash1/mod.json
echo '{"id":"clash2","name":"Clash two","version":"1","network":"client"}' > $S/mods/clash2/mod.json
echo '{"id":"oldgame","name":"Old","version":"1","game":"othergame","network":"client"}' > $S/mods/rival/../oldgame.json
cp $R/projects/sandbox/mods/moonboots/thumb.png $S/mods/clash1/assets/shared.png; cp $R/projects/sandbox/mods/moonboots/thumb.png $S/mods/clash2/assets/shared.png
echo '{"id":"slow","name":"Slow","version":"1","network":"client"}' > $S/mods/slow/mod.json
cat > $S/mods/slow/autoload/slow.lua <<'L'
local S = {}
function S:update(dt) local t = os.clock() while os.clock() - t < 0.012 do end end
return S
L
python3 - <<P
import json; p='$S/mods.json'; j=json.load(open(p)); j['enabled']=j['enabled']+['rival','needy','clash1','clash2','slow']; j['order']=j['order']+['rival','needy','clash1','clash2','slow']; json.dump(j,open(p,'w'))
P
game $S 8005; $K wait 300 >/dev/null
L=$($K mods.list)
ok "a conflict is shown, the later one stays off" "$(echo "$L" | jq_ "[m for m in d['mods'] if m['id']=='rival'][0]['problems'][0].startswith('conflicts with Moon boots') and not [m for m in d['mods'] if m['id']=='rival'][0]['active']")" "True"
ok "a missing need is shown" "$(echo "$L" | jq_ "[m for m in d['mods'] if m['id']=='needy'][0]['problems']")" "['needs the mod missing-lib@^2 (enable or install it)']"
ok "a file two mods replace is shown" "$(echo "$L" | jq_ "'assets/shared.png also comes from clash1' in ' '.join([m for m in d['mods'] if m['id']=='clash2'][0]['warnings'])")" "True"
ok "the over-budget mod was stopped" "$(echo "$L" | jq_ "[m for m in d['mods'] if m['id']=='slow'][0]['stopped'].startswith('stopped: its scripts used')")" "True"
ok "the others still run" "$(echo "$L" | jq_ "[m for m in d['mods'] if m['id']=='moonboots'][0]['active']")" "True"
$K shell.open mods >/dev/null; $K wait 10 >/dev/null; $K shot $B/mods_problems.png --window >/dev/null; sleep 2
$K shell.title >/dev/null; $K wait 30 >/dev/null
echo "5 multiplayer: a client without the server's mod is told which"
$K net.host 27410 noupnp >/dev/null; $K wait 30 >/dev/null
game $C 8006
KOSMOS_PORT=8006 $K net.join 127.0.0.1:27410 >/dev/null; sleep 6
WHY=$(KOSMOS_PORT=8006 $K net.status | jq_ "d.get('lastError','')")
echo "    client: $WHY"
ok "told which mod is missing" "$(echo "$WHY" | grep -c 'Moon boots 1.0.0 (moonboots)')" "1"
KOSMOS_PORT=8006 $K quit >/dev/null; sleep 3
mkdir -p $C/mods; cp $KMOD $C/mods/; echo '{"order":["moonboots"],"enabled":["moonboots"]}' > $C/mods.json
game $C 8006
KOSMOS_PORT=8006 $K net.join 127.0.0.1:27410 >/dev/null; sleep 8
ok "with the mod it joins" "$(KOSMOS_PORT=8006 $K net.status | jq_ "d.get('role')")" "client"
KOSMOS_PORT=8006 $K quit >/dev/null; $K quit >/dev/null; sleep 3
pgrep -af "kosmos-polishC/mods" | grep -v pgrep && echo "LEFTOVER"
echo "$fails failure(s)"
exit $fails
