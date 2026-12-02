#!/bin/sh
set -eu
iptables -P FORWARD DROP
iptables -A FORWARD -i ccwg -o ccwg -s 10.219.198.3 -d 10.219.198.2 -p tcp --dport 2222 -j ACCEPT
iptables -A FORWARD -i ccwg -o ccwg -s 10.219.198.4 -d 10.219.198.2 -p tcp --dport 2222 -j ACCEPT
iptables -A FORWARD -i ccwg -o ccwg -s 10.219.198.2 -d 10.219.198.3 -m conntrack --ctstate ESTABLISHED -j ACCEPT
iptables -A FORWARD -i ccwg -o ccwg -s 10.219.198.2 -d 10.219.198.4 -m conntrack --ctstate ESTABLISHED -j ACCEPT
iptables -A INPUT -i ccwg -j DROP
ip link add ccwg type wireguard
wg setconf ccwg /cfg/wg.conf
ip addr add 10.219.198.1/24 dev ccwg
ip link set ccwg up
exec sleep "${1:?lifetime in seconds required}"
