#!/bin/bash
#
# truck-wifi.sh - run the truck's own Wi-Fi network (ap0) and the shop Wi-Fi
# (wlan0) on the CM3's single radio. Run by truck-wifi.service.
#
# One radio means one channel: the shop connection is held to 2.4 GHz and the
# access point follows its channel. The shop is only looked for while parked,
# so the truck's network is left alone while driving. The loop also rebuilds
# everything after a sleep or a driver reload, which remove ap0, and reloads
# the driver after FAIL_MAX failed joins in a row (the radio can get stuck
# refusing to associate until it is reset).
#
# Shop settings are changed in memory only and restored on stop.

CONF=/etc/truck-wifi/truck-wifi.conf
PASS_FILE=/etc/truck-wifi/password
RULES=/etc/truck-wifi/firewall.nft
STATE=/run/truck-wifi
STA=wlan0
AP=ap0
AP_CON=truck-wifi
TICK=${TICK:-5}
WAIT=30
FAIL_MAX=3

# Defaults; override in $CONF.
SHOP_PROFILE=DebtRidge
SSID=evj55
ADDR=10.55.0.1/24
CHANNEL=1
# shellcheck source=/dev/null
[ -r "$CONF" ] && . "$CONF"

shop_get() {
	nmcli --escape no -g "$1" connection show "$SHOP_PROFILE" 2> /dev/null
}

freq_of() {
	iw dev "$1" info 2> /dev/null |
	    sed -n 's/.*channel [0-9]* (\([0-9]*\) MHz).*/\1/p'
}

is_up() {
	nmcli -g GENERAL.STATE device show "$1" 2> /dev/null | grep -q '^100'
}

# Driving = the VCU is sending 0x512 and its byte 3 says the park pawl is out.
# No frame means the truck is off, which counts as parked.
driving() {
	local data

	data=$(timeout 2 candump -L -n 1 any,512:7FF 2> /dev/null |
	    sed 's/.*#//')
	[ "${#data}" -ge 8 ] && [ "${data:6:2}" = "00" ]
}

# Frequencies (MHz) the shop network is visible on, 2.4 GHz only.
shop_freqs() {
	local ssid

	ssid=$(shop_get 802-11-wireless.ssid)
	nmcli -t -f SSID,FREQ device wifi list ifname "$STA" --rescan yes |
	    awk -F: -v s="$ssid" '$1 == s && $2 + 0 < 3000 { print $2 + 0 }'
}

# Take over the shop profile, remembering its settings for restore().
claim_shop() {
	[ -f "$STATE/claimed" ] && return
	[ -n "$(shop_get connection.id)" ] || return
	shop_get 802-11-wireless.band > "$STATE/band"
	# nmcli prints an unset channel as 0 but only accepts "" for it.
	shop_get 802-11-wireless.channel | sed 's/^0$//' > "$STATE/channel"
	shop_get 802-11-wireless.bssid > "$STATE/bssid"
	shop_get connection.autoconnect > "$STATE/autoconnect"
	if nmcli connection modify --temporary "$SHOP_PROFILE" \
	    802-11-wireless.channel "" 802-11-wireless.bssid "" \
	    802-11-wireless.band bg connection.autoconnect no; then
		touch "$STATE/claimed"
	fi
}

restore() {
	ap_down
	[ -f "$STATE/claimed" ] || return
	nmcli connection modify --temporary "$SHOP_PROFILE" \
	    802-11-wireless.band "$(cat "$STATE/band")" \
	    802-11-wireless.channel "$(cat "$STATE/channel")" \
	    802-11-wireless.bssid "$(cat "$STATE/bssid")" \
	    connection.autoconnect "$(cat "$STATE/autoconnect")"
	rm -f "$STATE/claimed"
	[ "$(systemctl is-system-running)" = "stopping" ] && return
	nmcli -w "$WAIT" connection up "$SHOP_PROFILE"
}

shop_up() {
	if nmcli -w "$WAIT" connection up "$SHOP_PROFILE" > /dev/null; then
		echo "shop Wi-Fi up, $(freq_of "$STA") MHz"
		return 0
	fi
	echo "shop Wi-Fi: could not join $SHOP_PROFILE"
	return 1
}

ap_down() {
	nmcli connection delete "$AP_CON" > /dev/null 2>&1
	iw dev "$AP" del 2> /dev/null
}

ap_up() {
	local chan=$1

	ap_down
	# No firewall, no network.
	if ! nft -f "$RULES"; then
		echo "truck Wi-Fi: firewall rules failed to load, not starting"
		return 1
	fi
	iw dev "$STA" interface add "$AP" type __ap || return 1
	for _ in 1 2 3 4 5; do
		nmcli device set "$AP" managed yes autoconnect no \
		    2> /dev/null && break
		sleep 1
	done
	nmcli connection add save no type wifi ifname "$AP" \
	    con-name "$AP_CON" autoconnect no ssid "$SSID" \
	    802-11-wireless.mode ap 802-11-wireless.band bg \
	    802-11-wireless.channel "$chan" \
	    802-11-wireless-security.key-mgmt wpa-psk \
	    802-11-wireless-security.proto rsn \
	    802-11-wireless-security.pairwise ccmp \
	    802-11-wireless-security.group ccmp \
	    802-11-wireless-security.pmf disable \
	    802-11-wireless-security.psk "$(cat "$PASS_FILE")" \
	    ipv4.method shared ipv4.addresses "$ADDR" \
	    ipv6.method disabled > /dev/null || return 1
	nmcli -w "$WAIT" connection up "$AP_CON" > /dev/null || return 1
	echo "truck Wi-Fi '$SSID' up, channel $chan"
}

reload_driver() {
	modprobe -r brcmfmac
	sleep 1
	modprobe brcmfmac
}

run() {
	local ap_freq drive=0 fails=0 freqs missing=0 next_ap=0 next_shop=0
	local sta_freq

	if [ ! -s "$PASS_FILE" ]; then
		echo "no password in $PASS_FILE"
		exit 1
	fi
	mkdir -p "$STATE"
	while :; do
		sleep "$TICK"

		# Give a resume from sleep time to bring the radio back.
		if [ ! -e "/sys/class/net/$STA" ]; then
			missing=$((missing + 1))
			if [ "$missing" -ge 6 ]; then
				echo "$STA is missing, reloading the driver"
				reload_driver
				missing=0
			fi
			continue
		fi
		missing=0
		claim_shop

		# Three readings in a row, so a glitch does not drop the shop.
		if driving; then
			drive=$((drive + 1))
		else
			drive=0
		fi

		sta_freq=
		is_up "$STA" && sta_freq=$(freq_of "$STA")
		ap_freq=
		is_up "$AP" && ap_freq=$(freq_of "$AP")

		if [ "$drive" -ge 3 ]; then
			if [ -n "$sta_freq" ]; then
				echo "driving, leaving the shop Wi-Fi"
				nmcli device disconnect "$STA" > /dev/null
				sta_freq=
			fi
			next_shop=0
		elif [ "$drive" -eq 0 ] && [ "${sta_freq:-9999}" -ge 3000 ] &&
		    [ "$SECONDS" -ge "$next_shop" ]; then
			next_shop=$((SECONDS + 60))
			freqs=$(shop_freqs)
			if [ -n "$freqs" ]; then
				# A different channel would fight the AP.
				if [ -n "$ap_freq" ] && ! grep -qx "$ap_freq" \
				    <<< "$freqs"; then
					ap_down
					ap_freq=
				fi
				if shop_up; then
					fails=0
				else
					fails=$((fails + 1))
					next_shop=$((SECONDS + 300))
				fi
				if [ "$fails" -ge "$FAIL_MAX" ]; then
					echo "shop Wi-Fi: $fails failed joins," \
					    "reloading the driver"
					ap_down
					reload_driver
					fails=0
					next_shop=0
					continue
				fi
			fi
			sta_freq=
			is_up "$STA" && sta_freq=$(freq_of "$STA")
		fi

		# On 5 GHz the ESP32s could not join, so wait for the move.
		if [ -n "$sta_freq" ]; then
			[ "$sta_freq" -ge 3000 ] && continue
			CHANNEL=$(((sta_freq - 2407) / 5))
		fi
		if [ "$ap_freq" != "$((2407 + CHANNEL * 5))" ] &&
		    [ "$SECONDS" -ge "$next_ap" ]; then
			if ! ap_up "$CHANNEL"; then
				echo "truck Wi-Fi: did not start, will retry"
				ap_down
				next_ap=$((SECONDS + 30))
			fi
		fi
	done
}

case "$1" in
run)		run ;;
restore)	restore ;;
*)		echo "usage: $0 run|restore"; exit 1 ;;
esac
