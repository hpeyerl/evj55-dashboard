#!/bin/bash
#
# install-truck-wifi.sh - install the truck Wi-Fi network on the CM3.
#
#   sudo cm3/install-truck-wifi.sh            into the running system; with the
#                                             read-only root, a reboot undoes it
#   sudo cm3/install-truck-wifi.sh /mnt/ro    permanently (between ro-rw, ro-ro)
#
# Then:  sudo systemctl start truck-wifi

set -e
ROOT=${1:-}
SRC=$(cd "$(dirname "$0")/target" && pwd)
PASS=$ROOT/etc/truck-wifi/password

if [ "$(id -u)" -ne 0 ]; then
	echo "Run this with sudo."
	exit 1
fi
for cmd in nmcli iw nft candump dnsmasq; do
	if ! command -v "$cmd" > /dev/null; then
		echo "Missing command: $cmd. Nothing was installed."
		exit 1
	fi
done

put() { install -D -o root -g root -m "$1" "$SRC/$2" "$ROOT/$2"; }

put 755 usr/local/sbin/truck-wifi.sh
put 755 usr/local/sbin/wifi-watchdog.sh
put 644 etc/systemd/system/truck-wifi.service
put 644 etc/truck-wifi/firewall.nft
# These two are edited on the box, so never overwrite them.
for f in etc/truck-wifi/truck-wifi.conf \
    etc/NetworkManager/dnsmasq-shared.d/truck-ecus.conf; do
	[ -e "$ROOT/$f" ] || put 644 "$f"
done

if [ ! -s "$PASS" ]; then
	if [ -n "$ROOT" ] && [ -s /etc/truck-wifi/password ]; then
		install -m 600 /etc/truck-wifi/password "$PASS"
	else
		(umask 077; tr -dc 'g-km-z' < /dev/urandom | head -c 16 \
		    > "$PASS")
	fi
fi
systemctl --root="${ROOT:-/}" enable truck-wifi.service
[ -n "$ROOT" ] || systemctl daemon-reload
echo "Installed. Network password: $(cat "$PASS")"
