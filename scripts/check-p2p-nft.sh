#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Two disposable network namespaces. No host configuration is loaded.
set -euo pipefail
export OUTSIDE_NET=$(readlink /proc/self/ns/net)
exec unshare -Urn bash -es <<'ISOLATED'
set -euo pipefail
[[ $(readlink /proc/self/ns/net) != "$OUTSIDE_NET" ]]
unshare -n sleep 30 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
for i in {1..50}; do
  [[ $(readlink /proc/self/ns/net) == $(readlink "/proc/$pid/ns/net") ]] || break
  sleep .02
done
[[ $(readlink /proc/self/ns/net) != $(readlink "/proc/$pid/ns/net") ]]
peer() { nsenter -t "$pid" -n -- "$@"; }
old=p2p-wlo1-17
ip link add "$old" type veth peer name receiver
ip link set receiver netns "$pid"
peer ip addr add 192.0.2.2/24 dev receiver
peer ip link set receiver up
ip addr add 192.0.2.1/24 dev "$old"
ip link set "$old" up
nft -f - <<'RULES'
define miracast = "p2p-wlo1-*"
table inet test {
 chain inbound {
  type filter hook input priority filter; policy drop;
  iifname "p2p-wlo1-\*" tcp dport 7236 counter drop
  iifname $miracast tcp dport 7236 counter accept
 }
 chain outbound {
  type filter hook output priority mangle; policy drop;
  oifname "p2p-wlo1-\*" udp dport 16384 counter drop
  oifname $miracast udp dport 16384 counter accept
 }
}
RULES
for name in p2p-wlo1-17 p2p-wlo1-18 wlo1; do
  if [[ $name != "$old" ]]; then
    ip link set "$old" down
    ip link set "$old" name "$name"
    ip link set "$name" up
  fi
  old=$name
  peer python3 -c 'import socket; s=socket.socket(); s.settimeout(.2); s.connect_ex(("192.0.2.1",7236))'
  python3 - "$name" <<'SEND'
import socket, sys
with socket.socket(type=socket.SOCK_DGRAM) as s:
    try:
        s.sendto(b"test", ("192.0.2.2", 16384))
    except PermissionError:
        if sys.argv[1] != "wlo1":
            raise
    else:
        if sys.argv[1] == "wlo1":
            raise SystemExit("Unexpected match on ordinary Wi-Fi")
SEND
  expected=2
  if [[ $name == p2p-wlo1-17 ]]; then expected=1; fi
  counters=$(nft list table inet test | grep -c "counter packets $expected bytes")
  [[ $counters == 2 ]]
  literal=$(nft list table inet test | grep -c "counter packets 0 bytes 0 drop")
  [[ $literal == 2 ]]
  echo "PASS $name TCP/UDP counters $expected, literal counters 0"
done
ISOLATED
