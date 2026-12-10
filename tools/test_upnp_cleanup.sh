#!/usr/bin/env bash
# test_upnp_cleanup.sh: router forwards left by a game that was killed are taken back by the next one. Runs ONLY against
# tools/fake_igd.py on 127.0.0.1 (KOSMOS_UPNP_URL): the real router is never asked.
#   tools/test_upnp_cleanup.sh <userdir> <live-port> <igd-port> <net-port>
set -u
ud="${1:?userdir}"; lp="${2:-8007}"; ip="${3:-27440}"; np="${4:-27426}"
here="$(cd "$(dirname "$0")/.." && pwd)"
K() { KOSMOS_PORT=$lp "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
maps() { curl -s "http://127.0.0.1:$ip/mappings"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
rm -rf "$ud"; mkdir -p "$ud/upnp"
python3 "$here/tools/fake_igd.py" "$ip" > "$ud/igd.log" 2>&1 &
igd=$!
sleep 0.5
export KOSMOS_UPNP_URL="http://127.0.0.1:$ip/rootDesc.xml"
start() { "$here/tools/headless.sh" "$ud" --project sandbox --live-port "$lp" --game & sleep 2; K wait-ready >/dev/null; }
start
lan=$(K net.firewall | j "d['lan'] or '127.0.0.1'")
K quit >/dev/null; sleep 1
echo "     this computer: $lan"
# leftovers of two dead games: one in the router's list only ("Kosmos <pid>"), one known from a ledger
curl -s -X POST "http://127.0.0.1:$ip/add?port=27441&proto=UDP&client=$lan&desc=Kosmos%20999999" >/dev/null
curl -s -X POST "http://127.0.0.1:$ip/add?port=27442&proto=TCP&client=$lan&desc=Kosmos" >/dev/null
curl -s -X POST "http://127.0.0.1:$ip/add?port=27443&proto=UDP&client=10.9.9.9&desc=Kosmos%20999997" >/dev/null   # (another computer's: kept)
echo "{\"pid\":999998,\"lan\":\"$lan\",\"forwards\":[{\"port\":27442,\"proto\":\"TCP\"}]}" > "$ud/upnp/forwards-999998.json"
start
K net.host "$np" >/dev/null; sleep 3
pid=$(pgrep -f "userdir $ud " | head -1)
check "stale forwards taken back (ledger + router list)" "$(maps | j "sorted(m['ext'] for m in d if m['ext'] in (27441,27442))")" "[]"
check "another computer's forward kept" "$(maps | j "len([m for m in d if m['ext']==27443])")" "1"
check "ours added, named with our pid" "$(maps | j "sorted(m['proto'] for m in d if m['ext']==$np and m['desc']=='Kosmos $pid')")" "['TCP', 'UDP']"
check "our ledger written" "$(ls "$ud/upnp" | tr '\n' ' ')" "forwards-$pid.json "
# killed: nothing taken back
kill -9 "$pid"; sleep 1
check "a killed game leaves its forwards" "$(maps | j "len([m for m in d if m['ext']==$np])")" "2"
start
K net.host $((np+1)) >/dev/null; sleep 3
pid2=$(pgrep -f "userdir $ud " | head -1)
check "the next game takes them back" "$(maps | j "len([m for m in d if m['ext']==$np])")" "0"
check "and the dead game's ledger is gone" "$(ls "$ud/upnp" | tr '\n' ' ')" "forwards-$pid2.json "
K quit >/dev/null; sleep 2
check "a clean exit takes its own back" "$(maps | j "len([m for m in d if m['desc'].startswith('Kosmos $pid2')])")" "0"
check "and removes its ledger" "$(ls "$ud/upnp" | wc -l)" "0"
kill $igd 2>/dev/null
echo "failures: $fails"
exit $fails
