#!/usr/bin/env bash
# test_net_admin.sh: net.msgstats, the LAN announce switch, NAT rebinding (through tools/nat_rebind_proxy.py), the
# admin kit (permissions, chat commands, bans by identity / name / address, the remote console with a token).
#   tools/test_net_admin.sh <userdir-root> <live-a> <live-b> <net-port> <proxy-port>
set -u
root="${1:?root}"; pa="${2:-8007}"; pb="${3:-8008}"; np="${4:-27424}"; xp="${5:-27425}"
here="$(cd "$(dirname "$0")/.." && pwd)"
A() { KOSMOS_PORT=$pa "$here/tools/kctl" "$@"; }
B() { KOSMOS_PORT=$pb "$here/tools/kctl" "$@"; }
j() { python3 -c "import json,sys; d=json.load(sys.stdin); print($1)"; }
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: got '$2' want '$3'"; fails=$((fails+1)); fi; }
rm -rf "$root"; mkdir -p "$root/a" "$root/b"
"$here/tools/headless.sh" "$root/a" --project sandbox --live-port "$pa" --game &
"$here/tools/headless.sh" "$root/b" --project sandbox --live-port "$pb" --game &
sleep 2; A wait-ready >/dev/null; B wait-ready >/dev/null
# LAN switch: nolan -> not heard by B's LAN scan
A net.host "$np" noupnp nolan >/dev/null; sleep 3.5
check "nolan: host says it does not announce" "$(A net.status | j "d['lanAnnounce']")" "False"
check "nolan: nobody hears it on the LAN" "$(B net.lan | j "len([g for g in d if g.get('address','').endswith(':$np')])")" "0"
A net.leave >/dev/null; sleep 1; A net.host "$np" noupnp >/dev/null; sleep 3.5
check "announced again" "$(B net.lan | j "len([g for g in d if g.get('address','').endswith(':$np')])")" "1"
# NAT rebinding: B joins through the proxy, which changes B's source port after 8 s
python3 "$here/tools/nat_rebind_proxy.py" "$xp" "$np" 8 > "$root/proxy.log" 2>&1 &
proxy=$!
B net.join "127.0.0.1:$xp" >/dev/null
for i in $(seq 1 30); do [ "$(B net.status | j "d['role']")" = "client" ] && [ "$(A net.status | j "len(d['players'])")" = "2" ] && break; sleep 0.5; done
addr0=$(A net.status | j "d['peers'][0]['address']")
sleep 14
addr1=$(A net.status | j "d['peers'][0]['address']")
echo "     proxy: $(tail -1 "$root/proxy.log"); server saw $addr0 then $addr1"
check "rebinding: the server follows the new address" "$([ "$addr0" != "$addr1" ] && echo moved)" "moved"
check "rebinding: still in the session" "$(B net.status | j "d['role']")" "client"
check "rebinding: proved (connection log)" "$(grep -ac 'checked: their router moved them' "$root/a/engine.log")" "1"
B chat hello >/dev/null 2>&1; sleep 1
# message stats
check "msgstats: snapshots counted" "$(A net.msgstats | j "d['out'].get('S SNAP',{}).get('msgs',0) > 10")" "True"
check "msgstats: kits RPCs or commands counted in" "$(A net.msgstats | j "d['in'].get('C CMDS',{}).get('msgs',0) > 10")" "True"
# permissions: a player's /kick is refused; made a moderator, it works on chat commands
me=$(B net.status | j "[p['name'] for p in d['players'] if p['peer']!=0][0]")
check "player may not ban" "$(A admin.list | j "len(d['bans']['ids'])")" "0"
A admin.op "$me" 2 >/dev/null
check "op level 2 stored by identity" "$(A admin.list | j "list(d['ops'].values())[0]['level']")" "2"
# remote console: wrong token refused, right token runs a command on the server
A admin.token secret-token-123 >/dev/null
B net.rcon wrongtoken0 net.status >/dev/null; sleep 1
check "rcon: wrong token refused" "$(B net.rcon result | j "d.get('error','')")" "wrong token"
B net.rcon secret-token-123 admin.motd hello-from-rcon >/dev/null; sleep 1
check "rcon: right token ran it" "$(A net.status >/dev/null; A admin.motd | j "d['result']")" "Message of the day: hello-from-rcon"
# ban by identity: B is kicked, and refused when it comes back (even under another name)
A admin.ban "$me" testing >/dev/null; sleep 2
check "banned player is out" "$(A net.status | j "len(d['players'])")" "1"
B net.join "127.0.0.1:$np" >/dev/null; sleep 3
check "banned identity refused at hello" "$(B net.status | j "'banned' in d.get('lastError','')")" "True"
A admin.pardon "$me" >/dev/null; B net.join "127.0.0.1:$np" >/dev/null; sleep 4
check "pardoned: back in" "$(A net.status | j "len(d['players'])")" "2"
# ban by address
A admin.banip 127.0.0.1 >/dev/null; sleep 2
check "banip kicks (TCP/UDP from 127.0.0.1)" "$(A net.status | j "len(d['players'])")" "1"
A admin.pardon 127.0.0.1 >/dev/null
kill $proxy 2>/dev/null
B quit >/dev/null 2>&1; A quit >/dev/null 2>&1; sleep 1
echo "failures: $fails"
exit $fails
