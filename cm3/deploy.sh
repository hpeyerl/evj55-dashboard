#!/bin/bash
#
# deploy.sh - cross-compile the dashboard here, upload it to the CM3, switch
# the service to it. Run on the dev box:
#
#   cm3/deploy.sh [host]          default host: ev-dashboard.local
#
# The new build is tried on the running system first. If it does not stay up,
# the CM3 goes back to what it had; only a working build is made permanent.

set -e
HOST=${1:-ev-dashboard.local}
REPO=$(cd "$(dirname "$0")/.." && pwd)
UNIT=$REPO/cm3/target/etc/systemd/system/dashboard.service
BIN=$REPO/build-arm64/dashboard

echo "== building"
cmake -S "$REPO" -B "$REPO/build-arm64" \
    -DCMAKE_TOOLCHAIN_FILE="$REPO/cmake/toolchain-aarch64.cmake" \
    -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build "$REPO/build-arm64" -j"$(nproc)"

echo "== uploading to $HOST"
scp -q "$BIN" "$HOST:/tmp/dashboard.new"
scp -q "$UNIT" "$HOST:/tmp/dashboard.service.new"

echo "== installing"
ssh "$HOST" 'sudo bash -s' << 'REMOTE'
NEW=/tmp/dashboard.new
NEW_UNIT=/tmp/dashboard.service.new
UNIT=/etc/systemd/system/dashboard.service
BIN=$(sed -n 's/^ExecStart=\([^ ]*\).*/\1/p' "$NEW_UNIT")
TRY=${TRY:-10}

put() {
	install -d -o hpeyerl -g hpeyerl "$(dirname "$1$BIN")" &&
	    install -o hpeyerl -g hpeyerl -m 755 "$NEW" "$1$BIN" &&
	    install -o root -g root -m 644 "$NEW_UNIT" "$1$UNIT"
}

undo() {
	cp -p /tmp/dashboard.service.old "$UNIT"
	if [ -e /tmp/dashboard.old ]; then
		install -o hpeyerl -g hpeyerl -m 755 /tmp/dashboard.old "$BIN"
	fi
	systemctl daemon-reload
	systemctl restart dashboard
	echo "FAILED: $1. The old dashboard is back."
	exit 1
}

chmod 755 "$NEW"
if ! libs=$(ldd "$NEW" 2>&1) || grep -q "not found" <<< "$libs"; then
	echo "FAILED: the new build cannot run on this box. Nothing changed."
	echo "$libs"
	exit 1
fi

rm -f /tmp/dashboard.old
cp -p "$UNIT" /tmp/dashboard.service.old || exit 1
if [ -e "$BIN" ]; then
	cp -p "$BIN" /tmp/dashboard.old || exit 1
fi

put "" || undo "could not install the new build"
systemctl daemon-reload
systemctl restart dashboard || undo "the new build did not start"
pid=$(systemctl show -p MainPID --value dashboard)
sleep "$TRY"
if ! systemctl is-active -q dashboard ||
    [ "$(systemctl show -p MainPID --value dashboard)" != "$pid" ]; then
	journalctl -u dashboard -n 20 --no-pager
	undo "the new build did not stay up"
fi

if mountpoint -q /mnt/ro; then
	trap 'sync; mount -o remount,ro /mnt/ro' EXIT
	if ! mount -o remount,rw /mnt/ro || ! put /mnt/ro ||
	    ! cmp -s "$NEW" "/mnt/ro$BIN" ||
	    ! cmp -s "$NEW_UNIT" "/mnt/ro$UNIT"; then
		echo "FAILED: running now, but not saved. A reboot may undo it."
		exit 1
	fi
fi
echo "OK: the new dashboard is running and will survive a reboot."
REMOTE
