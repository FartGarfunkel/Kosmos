#!/usr/bin/env bash
# Game UI regression (engine/ui*.cpp, projects/sandbox/ui): runs the sandbox UI demo headless in game mode and drives
# it like a player: keyboard menus, settings, text entry, inventory, dialogue, clicking a world panel, a virtual
# gamepad, split-screen. Prints focus/state after each step; screenshots go to $1 (default /tmp/kosmos-ui-test).
#   tools/ui_test.sh [outdir] [port]
set -u
cd "$(dirname "$0")/.."
SP="${1:-/tmp/kosmos-ui-test}"
mkdir -p "$SP"
export KOSMOS_PORT="${2:-7960}"
K=tools/kctl
rm -rf "$SP/userdir"
(tools/headless.sh "$SP/userdir" --project sandbox --live-port "$KOSMOS_PORT" --game --scene projects/sandbox/scenes/ui_demo.json &)
sleep 3
$K wait-ready 60 >/dev/null
f() { $K ui.focus ${2:-0} | python3 -c "import json,sys; d=json.load(sys.stdin); f=d['focus']; print('  $1 ->', (f['doc']+'#'+f['id']) if f else None, '| capturing', d['capturing'])"; }
key() { $K input.key "$1" 2 >/dev/null; $K wait ${2:-4} >/dev/null; }
echo "1 HUD + world panels"; $K wait 30 >/dev/null; $K shot $SP/1_hud_world.png >/dev/null
echo "2 pause menu (Escape) and keyboard nav"; key Escape; f Escape; key Down; f Down; key Down; f Down; key Up; f Up
t0=$($K stats | python3 -c "import json,sys; print(json.load(sys.stdin)['simTime'])"); $K wait 30 >/dev/null
t1=$($K stats | python3 -c "import json,sys; print(json.load(sys.stdin)['simTime'])"); echo "  paused: simTime $t0 -> $t1"
$K shot $SP/2_pause.png >/dev/null
echo "3 settings (Return), language, text entry, back"; key Return 10; f Return
# (parity1) the language row can wrap (the sandbox has 6 languages): move until the wanted element has focus
fid() { $K ui.focus | python3 -c "import json,sys; f=json.load(sys.stdin)['focus']; print(f['id'] if f else '')"; }
until_focus() { for i in 1 2 3 4 5 6 7 8; do [ "$(fid)" = "$2" ] && break; key $1; done; }
until_focus Down name; f Down; key End; $K ui.type " of the Coast" >/dev/null; $K wait 3 >/dev/null; echo "  profile.name = $($K ui.get profile.name)"
key Up; until_focus Right lang_en; f Right; key Return 20; echo "  language: $($K ui.lang | python3 -c "import json,sys; print(json.load(sys.stdin)['language'])")"
$K wait 20 >/dev/null; $K shot $SP/3_settings_en.png >/dev/null
$K ui.lang de >/dev/null; $K wait 20 >/dev/null; $K shot $SP/3b_settings_de.png >/dev/null; $K ui.lang en >/dev/null; $K wait 10 >/dev/null
key Escape; f "Escape (back to pause)"; key Escape; f "Escape (resume)"
echo "4 inventory (I), arrows"; key I 10; f I; key Right; key Right; key Down; f "Right Right Down"; echo "  selected = $($K ui.get inventory.selected)"
$K wait 20 >/dev/null; $K shot $SP/4_inventory.png >/dev/null; key I; f "I (close)"
echo "5 dialogue (T), choose 2"; key T 10; f T; key Down; key Return 10; echo "  dialogue.text = $($K ui.get dialogue.text)"
$K wait 20 >/dev/null; $K shot $SP/5_dialogue.png >/dev/null; key Escape; f "Escape (close)"
echo "6 world panel: crosshair + mouse / interact"
pos=$($K ent.get Player | python3 -c "import json,sys; d=json.load(sys.stdin); p=d['pos']; print(p[0],p[1],p[2])"); read px py pz <<< "$pos"
$K ent.set Terminal pos "[$(python3 -c "print($px+0.58)"),$(python3 -c "print($py+1.013)"),$(python3 -c "print($pz-2.5)")]" >/dev/null; $K ent.set Terminal rot "[1,0,0,0]" >/dev/null; $K wait 5 >/dev/null
$K input.mouse left 3 >/dev/null; $K wait 4 >/dev/null; $K input.key E 3 >/dev/null; $K wait 4 >/dev/null; echo "  terminal.clicks = $($K ui.get terminal.clicks)"
$K wait 20 >/dev/null; $K shot $SP/6_world_click.png >/dev/null
echo "7 virtual gamepad: navigation and split-screen"
$K input.vpad add >/dev/null; key Escape; $K input.vpad 0 Down >/dev/null; f "pad Down"; $K input.vpad 0 A >/dev/null; $K wait 5 >/dev/null; f "pad A"
$K input.vpad 0 B >/dev/null; $K wait 3 >/dev/null; f "pad B"; $K input.vpad 0 B >/dev/null; $K wait 3 >/dev/null; f "pad B"
# pad 0 is player 1's (the first pad touched); Start on a second pad adds player 2, whose Start opens their own menu
$K input.vpad add >/dev/null; $K wait 5 >/dev/null
$K input.vpad 1 Start >/dev/null; $K wait 60 >/dev/null; $K log | grep -i "joined" | tail -1
$K input.vpad 1 Start >/dev/null; $K wait 10 >/dev/null; f "player 1" 0; f "player 2 (pad Start)" 1
$K ui.set hud.health 23 0 >/dev/null; $K ui.set hud.health 91 1 >/dev/null; key I 10; $K wait 30 >/dev/null; $K shot $SP/7_split.png --window >/dev/null
echo "8 cost"; $K ui.list | python3 -c "import json,sys; d=json.load(sys.stdin); print('  ui cpu ms/frame', round(d['cpuMs'],3), '| handlers', d['handlers'], '| surfaces', [(s['name'], s['size'], round(s['dp'],2)) for s in d['surfaces']])"
$K stats | python3 -c "import json,sys; d=json.load(sys.stdin); print('  fps', round(d['fps']), 'frameMs', round(d['frameMs'],2))"
echo "9 log warnings/errors from the UI:"; $K log 400 | grep -i "ui:" | grep -iv "font face\|changed\|reloaded\|language" | head -5
$K quit >/dev/null
ls "$SP"/*.png
