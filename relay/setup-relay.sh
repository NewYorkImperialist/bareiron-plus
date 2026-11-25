#!/usr/bin/env bash
# Sets up an Ubuntu cloud VM as a public relay for the ESP32 bareiron server.
# Players connect to this VM on TCP 25565; traffic is forwarded through a
# WireGuard tunnel that the ESP32 opens outward from the home network.
#
# Run on the VM as root:  sudo bash setup-relay.sh
# Prints the keys/settings to put in include/globals.h at the end.
set -euo pipefail

WG_PORT=51820
MC_PORT=25565
RELAY_ADDR=10.8.0.1
ESP_ADDR=10.8.0.2

apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq wireguard iptables-persistent >/dev/null

mkdir -p /etc/wireguard && cd /etc/wireguard
umask 077
[ -f relay.key ] || wg genkey > relay.key
[ -f esp32.key ] || wg genkey > esp32.key
wg pubkey < relay.key > relay.pub
wg pubkey < esp32.key > esp32.pub

# The default interface to the internet (ens3 on Oracle, eth0 elsewhere)
WAN_IF=$(ip -4 route show default | awk '{print $5; exit}')

cat > wg0.conf <<EOF
[Interface]
Address = ${RELAY_ADDR}/24
ListenPort = ${WG_PORT}
PrivateKey = $(cat relay.key)

# Forward Minecraft traffic arriving from the internet to the ESP32 ...
PostUp = iptables -t nat -A PREROUTING -i ${WAN_IF} -p tcp --dport ${MC_PORT} -j DNAT --to-destination ${ESP_ADDR}:${MC_PORT}
# ... and rewrite the source to this relay, so the ESP32 sends replies back
# through the tunnel instead of out its home WiFi.
PostUp = iptables -t nat -A POSTROUTING -o wg0 -p tcp --dport ${MC_PORT} -j MASQUERADE
PostUp = iptables -I FORWARD 1 -i ${WAN_IF} -o wg0 -p tcp --dport ${MC_PORT} -j ACCEPT
PostUp = iptables -I FORWARD 1 -i wg0 -o ${WAN_IF} -m state --state ESTABLISHED,RELATED -j ACCEPT
# Players announce a 1460-byte MSS, but the tunnel only fits 1420-byte packets.
# Without this, the ESP32's big chunk packets don't fit and the client times out.
PostUp = iptables -t mangle -A FORWARD -o wg0 -p tcp --tcp-flags SYN,RST SYN -j TCPMSS --set-mss 1360
PostDown = iptables -t mangle -D FORWARD -o wg0 -p tcp --tcp-flags SYN,RST SYN -j TCPMSS --set-mss 1360
PostDown = iptables -t nat -D PREROUTING -i ${WAN_IF} -p tcp --dport ${MC_PORT} -j DNAT --to-destination ${ESP_ADDR}:${MC_PORT}
PostDown = iptables -t nat -D POSTROUTING -o wg0 -p tcp --dport ${MC_PORT} -j MASQUERADE
PostDown = iptables -D FORWARD -i ${WAN_IF} -o wg0 -p tcp --dport ${MC_PORT} -j ACCEPT
PostDown = iptables -D FORWARD -i wg0 -o ${WAN_IF} -m state --state ESTABLISHED,RELATED -j ACCEPT

[Peer]
# The ESP32
PublicKey = $(cat esp32.pub)
AllowedIPs = ${ESP_ADDR}/32
EOF

# Allow the VM to forward packets
echo 'net.ipv4.ip_forward=1' > /etc/sysctl.d/99-relay.conf
sysctl -q --system

# Ubuntu images on Oracle ship a restrictive iptables INPUT chain; open our ports
iptables -C INPUT -p udp --dport ${WG_PORT} -j ACCEPT 2>/dev/null || iptables -I INPUT 1 -p udp --dport ${WG_PORT} -j ACCEPT
iptables -C INPUT -p tcp --dport ${MC_PORT} -j ACCEPT 2>/dev/null || iptables -I INPUT 1 -p tcp --dport ${MC_PORT} -j ACCEPT
netfilter-persistent save >/dev/null

systemctl enable --now wg-quick@wg0 >/dev/null 2>&1
systemctl restart wg-quick@wg0

PUBLIC_IP=$(curl -s -4 https://ifconfig.me || echo "<this VM's public IP>")
echo
echo "=== Put these in include/globals.h ==="
echo "#define WG_ENDPOINT \"${PUBLIC_IP}\""
echo "#define WG_PRIVATE_KEY \"$(cat esp32.key)\""
echo "#define WG_PEER_PUBLIC_KEY \"$(cat relay.pub)\""
