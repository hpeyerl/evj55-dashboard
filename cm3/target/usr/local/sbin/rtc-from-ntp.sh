#!/bin/sh
#
# rtc-from-ntp.sh - once NTP has synced this boot, write the clock to the
# RTC (UTC), so the next boot starts from it. Waits as long as it takes;
# with no network (the truck) it never writes.

until [ "$(timedatectl show -p NTPSynchronized --value)" = yes ]; do
	sleep 30
done
/sbin/hwclock --systohc --utc && echo "rtc: RTC set from NTP time"
