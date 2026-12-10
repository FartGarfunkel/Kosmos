#!/usr/bin/env bash
# Kosmos self-tests, headless, with a pass/fail line each; exits non-zero when any fails (CI: .github/workflows/build.yml).
#   tools/run_tests.sh [outdir] [live-port] [--quick] [--wine]
#     --quick  CPU tests only: voxel.selftest, script.check, feel.test, audio.test (no GPU read-backs, no UI scripts)
#     --wine   the Windows build (build-win/, tools/wine.sh) instead of the Linux one; the UI scripts are Linux-only
# Baselines live in tests/: feel_expected.json (every true/false outcome of feel.test all), ui_test.expected (what
# tools/ui_test.sh prints, minus timings). Logs and results go to <outdir>. Never the owner's port or user folder.
set -u
cd "$(dirname "$0")/.."
OUT="${1:-${TMPDIR:-/tmp}/kosmos-tests}"
PORT="${2:-8013}"
QUICK=0 WINE=0
for a in "${@:3}"; do
  case "$a" in --quick) QUICK=1 ;; --wine) WINE=1 ;; esac
done
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
export KOSMOS_PORT="$PORT"
K=tools/kctl
fails=0
ok() { echo "OK    $1"; }
bad() { echo "FAIL  $1${2:+: $2}"; fails=$((fails + 1)); }
# jcheck <name> <python expression on d (the answer)> <kctl command...>: the answer is kept in <outdir>/<name>.json
jcheck() {
  local name="$1" expr="$2"; shift 2
  if ! timeout 600 $K "$@" > "$OUT/$name.json" 2> "$OUT/$name.err"; then bad "$name" "kctl $* failed ($(head -c 200 "$OUT/$name.err"))"; return; fi
  local why
  why=$(python3 - "$OUT/$name.json" "$expr" <<'EOF'
import json, sys
try:
    d = json.load(open(sys.argv[1]))
except Exception as e:
    print("not JSON: %s" % e); sys.exit(1)
try:
    r = eval(sys.argv[2], {"d": d, "abs": abs, "all": all, "any": any, "json": json, "open": open})
except Exception as e:
    print("check raised %r" % e); sys.exit(1)
if r is True or (isinstance(r, (list, tuple)) and len(r) == 0): sys.exit(0)
print(r if r not in (False, None) else "check false"); sys.exit(1)
EOF
  ) && ok "$name" || bad "$name" "$why"
}

start() {   # the sandbox project in the editor, headless
  rm -rf "$OUT/userdir"
  if [ "$WINE" = 1 ]; then (tools/wine.sh "$OUT/userdir" --project sandbox --live-port "$PORT" --editor &)
  else (tools/headless.sh "$OUT/userdir" --project sandbox --live-port "$PORT" --editor &); fi
  sleep 3
  timeout 400 $K wait-ready 360 > /dev/null 2>&1
}
stop() {
  $K quit > /dev/null 2>&1; sleep 3
  # (Wine: the test prefix's wineserver goes too; tools/wine.sh's default prefix, never ~/.wine)
  if [ "$WINE" = 1 ]; then WINEPREFIX="${WINEPREFIX:-$HOME/.cache/kosmos-wine}" wineserver -k 2> /dev/null; sleep 1; fi
}

if ! start; then
  bad "start" "the engine did not answer on port $PORT (log: $OUT/userdir/engine.log)"
  echo "$fails failure(s)"; exit 1
fi
ok "start ($( [ "$WINE" = 1 ] && echo "Windows build under Wine" || echo "Linux build"), sandbox, port $PORT)"

jcheck voxel.selftest 'all([d["binaryRoundTrip"], d["jsonRoundTrip"], d["packedSame"], d["editsThroughPacked"]]) and d["raycastAgree"].split("/")[0] == d["raycastAgree"].split("/")[1] or d' voxel.selftest
jcheck script.check '[k for k, v in d.items() if v != "ok" and k != "_types"]' script.check
# type-checker findings (Luau.Analysis) are warnings in the editor's Problems panel: shown here, not counted
python3 -c 'import json,sys; t=json.load(open(sys.argv[1])).get("_types",{}); [print("NOTE  type warnings in %s: %s" % (f, w[0]["message"])) for f, w in t.items() if w]' "$OUT/script.check.json" 2> /dev/null
$K play > /dev/null; $K wait 60 > /dev/null
jcheck feel.test '[k + " is " + str(not v) for k, v in json.load(open("tests/feel_expected.json"))["expect"].items() if eval("d" + "".join("[%r]" % p if not p.isdigit() else "[%s]" % p for p in k.replace("[", ".").replace("]", "").split(".")), {"d": d}) != v]' feel.test all
$K stop > /dev/null
jcheck audio.test '[t for t in d["car"]["track"] if abs(t["measured_hz"] - t["expected_hz"]) > 0.05 * t["expected_hz"]] + ([] if abs(d["music"]["off_the_bar_ms"]) < 5 else ["music off the bar"]) + ([] if d["bench64"]["percent_of_realtime"] < 100 else ["mixer slower than real time"])' audio.test all "$OUT/audio"
if [ "$QUICK" = 0 ]; then
  jcheck env.gpucheck 'd["meanCosine"] > 0.95 or d' env.gpucheck
  jcheck water.check 'd["maxDiff"] < 0.1 or d' water.check
  $K shot "$OUT/editor.png" --window > /dev/null 2>&1 && [ -s "$OUT/editor.png" ] && ok "screenshot ($OUT/editor.png)" || bad "screenshot"
  errs=$(grep -c -E "shader [^ ]+ (\(|link:)|: cannot read|shaders failed" "$OUT/userdir/engine.log")   # (render.cpp's messages)
  [ "$errs" = 0 ] && ok "shaders (no compile errors in the log)" || bad "shaders" "$errs compile errors in the log"
fi
stop
# the engine process itself (kosmos or kosmos.exe with this live port), not anything whose command line mentions the
# port (the launcher script, the shell running this test); it gets 10 s to go
engine_on_port() {
  for p in $(pgrep -x kosmos; pgrep -x kosmos.exe); do
    tr '\0' ' ' < /proc/$p/cmdline 2> /dev/null | grep -q -- "--live-port $PORT\b" && return 0
  done
  return 1
}
for i in $(seq 1 50); do engine_on_port || break; sleep 0.2; done
engine_on_port && bad "quit" "the engine on port $PORT is still running 10 s after quit"

if [ "$QUICK" = 0 ] && [ "$WINE" = 0 ]; then
  tools/ui_test.sh "$OUT/ui" "$PORT" > "$OUT/ui_test.txt" 2>&1
  if diff <(grep -v -E "simTime|ui cpu|fps |joined|\.png$" "$OUT/ui_test.txt") tests/ui_test.expected > "$OUT/ui_test.diff"; then ok "ui_test.sh"
  else bad "ui_test.sh" "differs from tests/ui_test.expected ($OUT/ui_test.diff)"; fi
  grep -q "paused: simTime \([0-9.]*\) -> \1$" "$OUT/ui_test.txt" && ok "ui_test.sh pause stops time" || bad "ui_test.sh pause stops time"
  tools/options_test.sh "$OUT/options" "$PORT" 27471 > "$OUT/options_test.txt" 2>&1
  sleep 3; pkill -f -- "--server --project sandbox --port 27471 --no-live --userdir $OUT/options/server" 2> /dev/null   # (its server can outlive it)
  n=$(grep -o "^[0-9]* failure(s)" "$OUT/options_test.txt" | grep -o "^[0-9]*")
  [ "${n:-x}" = 0 ] && ok "options_test.sh" || bad "options_test.sh" "${n:-?} failure(s) ($OUT/options_test.txt)"
fi
echo "$fails failure(s)"
[ "$fails" = 0 ]
