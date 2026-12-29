#!/bin/bash
#
# sd-format.sh - ERASE an SD card and format it for the trip recorder.
#
#   sudo cm3/sd-format.sh /dev/mmcblkN
#
# One ext4 partition, label TRIPS, with a trips/ directory. ext4's journal
# means a power cut costs at most the last second or so of the open trip.
# Refuses the disk that holds the root filesystem.

set -e
DEV=$1

if [ "$(id -u)" -ne 0 ]; then
	echo "Run this with sudo."
	exit 1
fi
if [ -z "$DEV" ] || [ ! -b "$DEV" ]; then
	echo "Usage: sudo $0 /dev/mmcblkN   (see lsblk)"
	exit 1
fi
ROOTDEV=/dev/$(lsblk -no PKNAME "$(findmnt -no SOURCE /mnt/ro 2>/dev/null ||
    findmnt -no SOURCE /)" 2>/dev/null)
if [ "$DEV" = "$ROOTDEV" ]; then
	echo "$DEV holds the root filesystem. Refusing."
	exit 1
fi

lsblk -o NAME,SIZE,MODEL,LABEL,MOUNTPOINT "$DEV"
printf 'Everything on %s will be erased. Type ERASE to continue: ' "$DEV"
read -r ans
[ "$ans" = ERASE ] || { echo "Nothing changed."; exit 1; }

umount "$DEV"* 2>/dev/null || true
wipefs -a -q "$DEV"		# old signatures (e.g. an ISO image) outside the new partition
sfdisk -q "$DEV" <<'EOF'
label: dos
type=83
EOF
PART=${DEV}p1
[ -b "$PART" ] || PART=${DEV}1
udevadm settle
mkfs.ext4 -q -F -L TRIPS -m 0 "$PART"
mkdir -p /tmp/sd-format.$$
mount "$PART" /tmp/sd-format.$$
mkdir "/tmp/sd-format.$$/trips"
umount /tmp/sd-format.$$
rmdir /tmp/sd-format.$$
echo "Done: $PART is ext4, label TRIPS, with trips/."
