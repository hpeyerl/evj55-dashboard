#!/bin/sh
#
# journal-save.sh - append this boot's new journal entries to the SD card
# (/mnt/sd/logs, one file per boot) so a power cycle does not lose them; the
# root and its journal are in RAM. Run by journal-save.timer.
#
# The card is read-only except during a trip, when the dashboard has it
# read-write. Read-only: remount rw, append, remount ro. Already rw: append
# and leave the mount to the dashboard.

SD=/mnt/sd
DIR=$SD/logs
STATE=/run/journal-save
MAX_KB=524288	# oldest boot files go first past this

mountpoint -q "$SD" || exit 0
mkdir -p "$STATE"
if [ ! -s "$STATE/name" ]; then
	echo "$(date +%Y%m%d-%H%M%S)-$(cut -c1-8 \
	    /proc/sys/kernel/random/boot_id).log" > "$STATE/name"
fi
name=$(cat "$STATE/name")

# The cursor moves on read; put it back if the append fails.
rm -f "$STATE/cursor.prev"
[ -f "$STATE/cursor" ] && cp "$STATE/cursor" "$STATE/cursor.prev"
journalctl -b -q --no-pager -o short-iso-precise \
    --cursor-file="$STATE/cursor" > "$STATE/chunk" || exit 1
if [ ! -s "$STATE/chunk" ]; then
	rm -f "$STATE/chunk"
	exit 0
fi

mode=$(awk -v m="$SD" '$2 == m { split($4, o, ","); print o[1] }' \
    /proc/mounts)
[ "$mode" = ro ] && ! mount -o remount,rw "$SD" && mode=fail

ok=0
if [ "$mode" != fail ] && mkdir -p "$DIR" &&
    cat "$STATE/chunk" >> "$DIR/$name"; then
	ok=1
	while [ "$(du -sk "$DIR" | cut -f1)" -gt "$MAX_KB" ]; do
		old=$(ls -1tr "$DIR" | head -1)
		[ -z "$old" ] || [ "$old" = "$name" ] && break
		rm -f "$DIR/$old"
	done
	sync -f "$DIR/$name"
fi
[ "$mode" = ro ] && mount -o remount,ro "$SD"

rm -f "$STATE/chunk"
if [ "$ok" = 0 ]; then
	if [ -f "$STATE/cursor.prev" ]; then
		mv "$STATE/cursor.prev" "$STATE/cursor"
	else
		rm -f "$STATE/cursor"
	fi
	exit 1
fi
exit 0
