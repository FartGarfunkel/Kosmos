#!/usr/bin/env bash
# Player-layer regression (engine/ui_options.cpp, ui_shell.cpp, ui_imgui.cpp, platform.cpp input v2, data/ui/shell):
# the sandbox headless in game mode at the title screen, driven by keyboard and a virtual gamepad through every shell
# screen: title, options (pages, values, reset, search), press-to-bind on keys and pad with a clash, the controller
# setup wizard, stick calibration, the on-screen keyboard, multiplayer host/join (a local dedicated server, no UPnP),
# pause, save with thumbnail, load, credits, quit to title + continue, captions, colour filter, text scale, glyphs,
# input modes (toggle), action sets, split-screen pause + leave, resolution scale.
# Prints a line per check (OK / FAIL) and the UI cost; screenshots go to $1.
#   tools/options_test.sh [outdir] [live-port] [net-port]
set -u
cd "$(dirname "$0")/.."
SP="${1:-/tmp/kosmos-options-test}"
mkdir -p "$SP"
export KOSMOS_PORT="${2:-7972}"
NETPORT="${3:-27201}"
export KOSMOS_NO_UPNP=1
K=tools/kctl
rm -rf "$SP/userdir" "$SP/server"
mkdir -p "$SP/server"
(tail -f /dev/null | timeout 600 build/bin/kosmos --server --project sandbox --port "$NETPORT" --no-live --userdir "$SP/server" > "$SP/server/server.log" 2>&1 &)
(tools/headless.sh "$SP/userdir" --project sandbox --live-port "$KOSMOS_PORT" --game --title &)
sleep 3
$K wait-ready 90 >/dev/null
fails=0
ok() { if [ "$2" = "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
focus() { $K ui.focus ${1:-0} | python3 -c "import json,sys; d=json.load(sys.stdin); f=d['focus']; print((f['doc'].split('/')[-1]+'#'+f['id']) if f else 'none')"; }
get() { $K ui.get "$1" ${2:-0} | python3 -c "
import json,sys
t=sys.stdin.read().strip()
try: v=json.loads(t)
except Exception: v=t
print(v if not isinstance(v,(dict,list)) else json.dumps(v))"; }
opt() { $K options.get "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print([v for k,v in d.items() if k!='default'][0])"; }
key() { $K input.key "$1" 2 >/dev/null; $K wait ${2:-4} >/dev/null; }
pad() { $K input.vpad ${3:-0} "$1" ${2:-3} >/dev/null; $K wait 3 >/dev/null; }

echo "1 title"
$K wait 20 >/dev/null
ok "title has focus" "$(focus)" "title.rml#newgame"
$K shot "$SP/1_title.png" >/dev/null

echo "2 options by keyboard"
# Down until Options has focus (the title's buttons vary: Mods in game builds, Achievements when the game has some)
for i in 1 2 3 4 5 6 7 8; do key Down; [ "$(focus)" = "title.rml#options" ] && break; done
ok "Down reaches Options" "$(focus)" "title.rml#options"
key Return 8
ok "options opens on its first row" "$(focus)" "options.rml#opt_language"
key Down; key Right; key Right
ok "Right twice: interface size" "$(opt gameUiScale)" "1.1"
key Delete
ok "Delete resets it" "$(opt gameUiScale)" "1.0"
key Up; key Up
ok "Up from the first row: the tabs" "$(focus)" "options.rml#tab_general"
$K ui.click tab_controls >/dev/null; $K wait 6 >/dev/null
$K shot "$SP/2_controls.png" >/dev/null

echo "3 press-to-bind: keyboard, clash, pad"
$K ui.click bkb_bind_jump >/dev/null; $K wait 3 >/dev/null
ok "capture listening" "$(get opt.capturing)" "True"
key E 6
ok "jump bound to E" "$($K input.bind jump key:E,pad:A | python3 -c "import json,sys; d=json.load(sys.stdin); print(d['clashes']['key:E'])")" "['interact']"
$K wait 4 >/dev/null; $K shot "$SP/3_clash.png" >/dev/null
$K input.vpad add >/dev/null; $K wait 5 >/dev/null
$K ui.click bpad_bind_jump >/dev/null; $K wait 3 >/dev/null
pad RB
ok "pad capture: jump on RB" "$($K input.bind jump key:E,pad:RB | python3 -c "import json,sys; print(json.load(sys.stdin)['bound'][1])")" "pad:RB"
$K input.bind jump reset >/dev/null
ok "reset: jump back to Space + A" "$($K input.bind jump reset | python3 -c "import json,sys; print(','.join(json.load(sys.stdin)['bound']))")" "key:Space,pad:A"

echo "4 controller setup wizard (virtual pad)"
$K ui.open ui/shell/padsetup.rml >/dev/null; $K wait 5 >/dev/null
pad Start; $K wait 3 >/dev/null
for b in A B X Y LB RB; do pad $b; done
$K input.vpad 0 axis LT 1 4 >/dev/null; $K wait 4 >/dev/null; $K input.vpad 0 axis RT 1 4 >/dev/null; $K wait 4 >/dev/null
$K shot "$SP/4_wizard.png" >/dev/null
for b in Back Start LS RS Up Down Left Right; do pad $b; done
for a in LX LY RX RY; do $K input.vpad 0 axis $a 1 4 >/dev/null; $K wait 4 >/dev/null; done
$K wait 4 >/dev/null
ok "wizard done" "$(get padsetup.what)" "Done"
ok "mapping saved" "$(grep -c 'a:b0,b:b1,x:b2,y:b3' "$SP/userdir/gamecontrollerdb.txt" 2>/dev/null)" "1"
$K ui.close ui/shell/padsetup.rml >/dev/null

echo "5 stick calibration (left stick resting at 0.12)"
# The screen measures by time (1 s settle + 1.2 s average) while vpad holds count frames: hold the stick from BEFORE
# the screen opens for far more frames than any frame rate needs, and read only once the screen reports it is done.
$K input.vpad 0 axis LX 0.12 3000 >/dev/null &
sleep 0.3; $K wait 5 >/dev/null
$K ui.open ui/shell/calibrate.rml >/dev/null
$K wait 20 >/dev/null; $K shot "$SP/5_calibrate.png" >/dev/null
for i in $(seq 1 40); do [ "$(get calib.phase)" = "2" ] && break; $K wait 15 >/dev/null; done
ok "rest measured" "$($K input.pads | python3 -c "import json,sys; print(round(json.load(sys.stdin)['pads'][0]['centre'][0],2))")" "0.12"
$K ui.close ui/shell/calibrate.rml >/dev/null; $K wait 3 >/dev/null
key Escape 6

echo "6 multiplayer: on-screen keyboard, join a local server"
$K ui.click multiplayer >/dev/null; $K wait 6 >/dev/null
ok "multiplayer focus" "$(focus)" "multiplayer.rml#mp_name"
pad A; $K wait 3 >/dev/null
for b in B B B B B B X Left A Left Left Left Left Left Left Left A Down A; do pad $b 2; done
ok "typed with the pad" "$(get mp.name)" "Ped"
$K shot "$SP/6_osk.png" --window >/dev/null
pad Start
ok "name saved" "$(opt playerName)" "Ped"
$K ui.emit shell join "127.0.0.1:$NETPORT" >/dev/null; $K wait 90 >/dev/null
ok "joined: menus closed" "$($K ui.list | python3 -c "import json,sys; d=json.load(sys.stdin); print(sum(1 for s in d['surfaces'] for x in s['docs'] if x['visible'] and x['capture']))")" "0"
ok "client in the world" "$($K net.status | python3 -c "import json,sys; print(json.load(sys.stdin).get('state'))")" "in the world"
$K net.leave >/dev/null; $K wait 20 >/dev/null

echo "7 pause, save, load, credits, quit to title, continue"
key Escape 6
ok "Escape: the engine's pause menu" "$(focus)" "pause.rml#resume"
$K shot "$SP/7_pause.png" >/dev/null
$K ui.click save >/dev/null; $K wait 6 >/dev/null; $K ui.click "slot_+new" >/dev/null; $K wait 30 >/dev/null
# (the thumbnail is written on a job after the pause menu's frame: under load it can take a few seconds)
thumb=False; for i in $(seq 1 20); do thumb=$($K save.list | python3 -c "import json,sys; d=json.load(sys.stdin); print(len(d)>0 and d[0]['thumb']!='')"); [ "$thumb" = True ] && break; $K wait 30 >/dev/null; done
ok "saved with a thumbnail" "$thumb" "True"
key Escape 6
$K ui.click load >/dev/null; $K wait 10 >/dev/null; $K shot "$SP/7b_load.png" >/dev/null; key Escape 6
$K ui.click multiplayer >/dev/null; $K wait 5 >/dev/null
$K ui.click mp_host >/dev/null; $K wait 10 >/dev/null
ok "hosting (no UPnP)" "$($K net.status | python3 -c "import json,sys; print(json.load(sys.stdin).get('role'))")" "host"
$K ui.emit shell disconnect >/dev/null; $K wait 5 >/dev/null; key Escape 6
$K shell.open credits >/dev/null; $K wait 8 >/dev/null; $K shot "$SP/7c_credits.png" >/dev/null; key Escape 6
$K ui.click totitle >/dev/null; $K wait 40 >/dev/null
ok "quit to title: Continue offered" "$(focus)" "title.rml#continue"
$K ui.click continue >/dev/null; $K wait 20 >/dev/null
ok "continue: playing" "$($K ui.focus | python3 -c "import json,sys; print(json.load(sys.stdin)['capturing'])")" "False"

echo "8 captions, colour filter, text scale, glyphs"
$K ui.caption "The beacon is lit. Follow the light down to the shore." Keeper 30 >/dev/null; $K wait 5 >/dev/null
$K shot "$SP/8_caption.png" >/dev/null
$K options.set access.colourFilter '"deuteranopia"' >/dev/null; $K wait 4 >/dev/null; $K shot "$SP/8b_deuteranopia.png" >/dev/null
$K options.set access.colourFilter '"none"' >/dev/null
$K options.set input.labels '"playstation"' >/dev/null
ok "glyph: PlayStation cross for jump" "$($K ui.glyph jump | python3 -c "import json,sys; print('cross' in json.load(sys.stdin)['pad'])")" "True"
$K options.set input.labels '"nintendo"' >/dev/null
ok "glyph: Nintendo labels the bottom button B" "$($K ui.glyph jump | python3 -c "import json,sys; d=json.load(sys.stdin); print('>B<' in d['pad'])")" "True"
$K options.set input.labels '"auto"' >/dev/null
$K options.set access.textScale 1.4 >/dev/null; key Escape 6; $K shot "$SP/8c_textscale.png" >/dev/null; key Escape 4
$K options.set access.textScale 1 >/dev/null

echo "9 input modes and sets"
$K input.mode crouch toggle >/dev/null
ok "crouch is a toggle" "$($K input.mode crouch | python3 -c "import json,sys; print(json.load(sys.stdin)['mode'])")" "toggle"
$K input.mode crouch default >/dev/null
$K input.sets -2 vehicle >/dev/null; $K input.sets -2 >/dev/null

echo "10 split-screen: player 2's own pause, leave"
$K input.vpad add >/dev/null; $K wait 5 >/dev/null; pad A
$K input.vpad 1 Start >/dev/null; $K wait 60 >/dev/null
$K input.vpad 1 Start >/dev/null; $K wait 10 >/dev/null
ok "player 2's pause" "$(focus 1)" "pause.rml#resume"
$K shot "$SP/10_split.png" --window >/dev/null
for i in 1 2 3; do pad Down 3 1; done
ok "player 2 on Leave" "$(focus 1)" "pause.rml#leave"
pad A 3 1; $K wait 10 >/dev/null
ok "player 2 left" "$($K log 30 | grep -c 'player 2 left')" "1"

echo "11 resolution scale 50%: views drawn smaller, UI crisp on the window"
$K options.set graphics.resolutionScale 0.5 >/dev/null; key Escape 8; $K shot "$SP/11_scale50.png" --window >/dev/null; key Escape 4
$K options.set graphics.resolutionScale 1 >/dev/null

echo "12 cost"
$K ui.list | python3 -c "import json,sys; d=json.load(sys.stdin); print('  ui cpu ms/frame', round(d['cpuMs'],3), '| surfaces', len(d['surfaces']))"
$K stats | python3 -c "import json,sys; d=json.load(sys.stdin); print('  fps', round(d['fps']), 'frameMs', round(d['frameMs'],2))"
echo "13 UI warnings/errors in the log:"; $K log 2000 | grep -i "ui:\|options:" | grep -i "warn\|error\|syntax\|could not" | head -5
$K quit >/dev/null
pkill -f "kosmos --server --project sandbox --port $NETPORT" 2>/dev/null
echo "$fails failure(s)"; ls "$SP"/*.png
