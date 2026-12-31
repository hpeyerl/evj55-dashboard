#!/bin/sh
# Re-stack CAN + DSI + wake + PCIe-off overlays onto the pristine base DTB,
# turn off SD UHS, and install. Run after any kernel/dtb update (which
# overwrites the fdtdir base and drops all of this).
#
# With the read-only root, run it between `sudo ro-rw` and `sudo ro-ro`:
# it writes the eMMC copy under /mnt/ro (U-Boot reads that one).
#
# SD UHS off: the CM4IO slot fails UHS (SDR104 tuning fails at boot; a card
# hot-inserted after a 1.8 V session never leaves busy). Without the cap
# the kernel stays at 3.3 V high speed, 50 MHz. Overlays can't delete a
# property, so fdtput does it after the stack.
set -e
R=""
mountpoint -q /mnt/ro && R=/mnt/ro
BASE=$R/usr/lib/linux-image-$(uname -r)/rockchip/rk3566-radxa-cm3-rpi-cm4-io.dtb
D=~/cm3-dtbo
[ -f "$BASE.orig" ] || sudo cp "$BASE" "$BASE.orig"   # first run: snapshot pristine
fdtoverlay -i "$BASE.orig" -o /tmp/_stacked.dtb "$D/mcp.dtbo" "$D/ws.dtbo" "$D/wake.dtbo" "$D/pcie.dtbo"
fdtput -d /tmp/_stacked.dtb /mmc@fe2b0000 sd-uhs-sdr104
# sanity: everything present (and UHS gone) before install
dts=$(dtc -I dtb -O dts /tmp/_stacked.dtb 2>/dev/null)
n_can=$(echo "$dts" | grep -c microchip,mcp2515)
n_panel=$(echo "$dts" | grep -c simple-panel-dsi)
n_wake=$(echo "$dts" | grep -c wakeup-source)
n_uhs=0	# the SD slot only; mmc@fe2c0000 (WiFi SDIO) keeps its UHS
fdtget /tmp/_stacked.dtb /mmc@fe2b0000 sd-uhs-sdr104 >/dev/null 2>&1 && n_uhs=1
echo "merged: can=$n_can panel=$n_panel wake=$n_wake sd-uhs=$n_uhs"
[ "$n_can" -ge 2 ] && [ "$n_panel" -ge 1 ] && [ "$n_wake" -ge 1 ] && [ "$n_uhs" -eq 0 ] || { echo "MERGE INCOMPLETE - not installing"; exit 1; }
sudo cp /tmp/_stacked.dtb "$BASE"
echo "installed stacked DTB -> $BASE"
