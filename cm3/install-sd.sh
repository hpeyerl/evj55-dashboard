#!/bin/bash
#
# install-sd.sh - mount the trip-recorder SD card on the CM3.
#
#   sudo cm3/install-sd.sh            into the running system; with the
#                                     read-only root, a reboot undoes it
#   sudo cm3/install-sd.sh /mnt/ro    permanently (between ro-rw, ro-ro)
#
# The card (ext4, label TRIPS; see sd-format.sh) mounts read-only at
# /mnt/sd. The dashboard switches it to read-write only while a trip is
# being recorded. nofail: a missing or bad card never holds up boot.
# Fsck runs at boot (pass 2). A card inserted after boot needs
# "sudo mount /mnt/sd" or a reboot, then a dashboard restart.

set -e
ROOT=${1:-}
LINE='LABEL=TRIPS /mnt/sd ext4 ro,noatime,nofail,errors=remount-ro,x-systemd.device-timeout=5s 0 2'

if [ "$(id -u)" -ne 0 ]; then
	echo "Run this with sudo."
	exit 1
fi

mkdir -p "$ROOT/mnt/sd"
sed -i '/^LABEL=TRIPS[[:space:]]/d' "$ROOT/etc/fstab"
echo "$LINE" >> "$ROOT/etc/fstab"
[ -n "$ROOT" ] || systemctl daemon-reload
echo "Installed: $LINE"
