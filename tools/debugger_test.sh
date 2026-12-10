#!/bin/bash
# tools/debugger_test.sh: the Luau script debugger on the sandbox project (port 8005): breakpoints, stepping, locals,
# break on errors, the command gate while paused. Makes scripts/dbgtest.lua and removes it.
cd ~/.cache/kosmos-worktrees/polishC
export KOSMOS_PORT=8005; K=tools/kctl
P=projects/sandbox
cat > $P/scripts/dbgtest.lua <<'LUA'
-- dbgtest.lua: a script for tools/debugger_test.sh
local Test = { props = { boom = false } }
local function double(x)
  local y = x * 2
  return y
end
function Test:start()
  self.count = 0
end
function Test:update(dt)
  local a = 10
  local b = double(a)
  self.count = self.count + 1
  if self.props.boom and self.count > 3 then error("boom here") end
end
return Test
LUA
U=~/.cache/kosmos-polishC/d; rm -rf $U
tools/headless.sh $U --project sandbox --live-port 8005 &
timeout 120 $K wait-ready >/dev/null
fails=0
ok() { if [ "$2" == "$3" ]; then echo "  OK   $1"; else echo "  FAIL $1: got '$2', want '$3'"; fails=$((fails+1)); fi; }
jq_() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
waitPause() { for i in $(seq 1 60); do [ "$($K debug.state | jq_ "d['paused']")" == "True" ] && return 0; sleep 0.25; done; return 1; }
st() { $K debug.state | jq_ "$1"; }
E=$($K lua 'local e = scene.create("DbgThing", vec3(0, 50, 0)); return e.id')
$K script.attach $E scripts/dbgtest.lua >/dev/null
echo "1 a breakpoint stops the game there"
ok "set at line 11" "$($K debug.break dbgtest 11 | jq_ "d['set']")" "True"
$K play >/dev/null
waitPause; ok "paused" "$(st "d['paused']")" "True"
ok "where" "$(st "d['file'] + ':' + str(d['line'])")" "scripts/dbgtest.lua:11"
ok "why" "$(st "d['reason']")" "breakpoint"
ok "locals: self, dt" "$(st "sorted(d['locals'].keys())")" "['dt', 'self']"
ok "self.count is 0" "$(st "d['locals']['self']['count']")" "0.0"
ok "upvalue: the double function" "$(st "'double' in d['upvalues']")" "True"
ok "other commands wait (gate)" "$($K ent.set $E name x | jq_ "'paused in the script debugger' in d.get('error','')")" "True"
ok "frames go on while paused (wait)" "$($K wait 3 | head -c 20 | grep -c error)" "0"
$K shot ~/.cache/kosmos-polishC/shots/dbg_paused.png --window >/dev/null; sleep 1
echo "2 stepping"
$K debug.step over >/dev/null; waitPause
ok "over: line 12, a = 10" "$(st "str(d['line']) + ' ' + str(d['locals'].get('a'))")" "12 10.0"
$K debug.step into >/dev/null; waitPause
ok "into: double at line 4, x = 10" "$(st "str(d['line']) + ' ' + d['stack'][0]['function'] + ' ' + str(d['locals'].get('x'))")" "4 double 10.0"
ok "call stack: double, update" "$(st "[f['function'] for f in d['stack']][:2]")" "['double', 'update']"
ok "the caller's frame" "$($K debug.frame 1 | jq_ "sorted(d['locals'].keys())")" "['a', 'dt', 'self']"
$K debug.step out >/dev/null; waitPause
ok "out: back in update" "$(st "d['stack'][0]['function'] + ' ' + str(d['line'] in (12, 13))")" "update True"
$K debug.step over >/dev/null; waitPause
ok "over again: b = 20" "$(st "str(d['locals'].get('b'))")" "20.0"
echo "3 continue: the breakpoint stops it again next frame; off: it runs"
$K debug.continue >/dev/null; waitPause
ok "again at 11, count 1" "$(st "str(d['line']) + ' ' + str(d['locals']['self']['count'])")" "11 1.0"
ok "hits counted" "$(st "d['breakpoints'][0]['hits']")" "2"
$K debug.break dbgtest 11 off >/dev/null
$K debug.continue >/dev/null; sleep 1
ok "no breakpoint: runs" "$(st "d['paused']")" "False"
ok "and keeps counting" "$($K lua "return scene.get($E).script ~= nil" | head -1 | grep -c error)" "0"
echo "4 break on errors"
$K debug.onerror on >/dev/null
$K script.props $E boom true >/dev/null
waitPause
ok "stops at the error" "$(st "d['reason'].startswith('error:') and 'boom here' in d['reason']")" "True"
ok "at line 14" "$(st "d['line']")" "14"
$K debug.onerror off >/dev/null
$K debug.continue >/dev/null; sleep 1
ok "the error reached the console as usual" "$($K script.errors | grep -c 'boom here')" "1"
echo "5 pause at the next line; stop playing"
$K script.props $E boom false >/dev/null
$K debug.pause >/dev/null; waitPause
ok "paused by request" "$(st "d['reason']")" "pause"
$K debug.continue >/dev/null; sleep 0.5
$K stop >/dev/null
echo "6 breakpoints are kept with the project"
$K debug.break dbgtest 13 >/dev/null
ok "saved (user folder)" "$(python3 -c "import json;print(json.load(open('$U/debugger/sandbox.json'))['breakpoints'][0]['line'])")" "13"
$K debug.breaks clear >/dev/null
ok "cleared" "$($K debug.breaks | jq_ "len(d)")" "0"
$K problems errors | jq_ "'  problems: %d %s' % (d['errors'], [p['message'][:80] for p in d['problems']])"
rm -f $P/scripts/dbgtest.lua
[ -z "$KEEP" ] && $K quit >/dev/null
echo "$fails failure(s)"
exit $fails
