#!/bin/sh
#
# rtc-to-system.sh - set the system clock from the RTC (CM4IO PCF85063,
# kept in UTC) early in boot, before the dashboard starts. Only moves the
# clock forward, and only if the RTC is ticking: a lost, stale or dead
# RTC never sets it. Without this the clock starts at a date stuck on the
# read-only root until NTP syncs.

RTC=/sys/class/rtc/rtc0

for i in 1 2 3 4 5 6 7 8 9 10; do	# the i2c driver may still be loading
	[ -r $RTC/since_epoch ] && break
	sleep 1
done
a=$(cat $RTC/since_epoch 2>/dev/null) || { echo "rtc: none"; exit 0; }
sleep 2
rtc=$(cat $RTC/since_epoch)
d=$((rtc - a))
if [ "$d" -lt 1 ] || [ "$d" -gt 3 ]; then	# a stopped or erratic RTC
	echo "rtc: not ticking ($a -> $rtc in 2 s), not used"
	exit 0
fi
now=$(date +%s)
if [ "$rtc" -gt "$now" ]; then
	/sbin/hwclock --hctosys --utc && echo "rtc: clock set from RTC"
else
	echo "rtc: RTC ($rtc) not ahead of the clock ($now), left alone"
fi
