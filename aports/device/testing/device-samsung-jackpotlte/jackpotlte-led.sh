#!/bin/sh
# Samsung Galaxy A8 (2018) notification / battery LED daemon.
#
# Drives the S2MU004 RGB indicator through the mainline multicolor LED class
# (/sys/class/leds/s2mu004:rgb) and reproduces the stock firmware's colours:
#
#   low battery (<= 15 %, unplugged)   blinking red   (500 ms on / 5 s off)
#   charging, below 100 %              solid red
#   fully charged (100 % / Full)       solid green
#   power-saver profile (unplugged)    solid amber
#   new notification                   solid blue    (until closed / TTL)
#   incoming call (ringing)            blinking blue (300 ms on / 300 ms off)
#
# Priority: incoming call > low battery > notification > full > charging >
# battery saver > off. "full overrides charging-red" and "low-battery blinks
# only when unplugged" are handled by the state resolution below.
#
# Notifications come from the user session bus (org.freedesktop.Notifications);
# ringing calls are polled from ModemManager on the system bus. Blinking is done
# by the kernel LED timer trigger, so the daemon can stay at a 2 s poll.
set -u

RUN=/run/jackpotlte-led
LED="${LED:-/sys/class/leds/s2mu004:rgb}"
# The gauge registers as "s2mu005-fuel-gauge", not as "battery": pick the
# supply that reports type=Battery instead of hardcoding a name.
if [ -z "${BAT:-}" ]; then
	for s in /sys/class/power_supply/*; do
		[ -r "$s/type" ] && [ "$(cat "$s/type" 2>/dev/null)" = Battery ] \
			&& BAT="$s" && break
	done
fi
BAT="${BAT:-/sys/class/power_supply/battery}"

LOW_CAP=${LOW_CAP:-15}
NOTIFY_TTL=${NOTIFY_TTL:-120}

RED="255 0 0"
GREEN="0 255 0"
BLUE="0 0 255"
AMBER="255 110 0"

log() { echo "jackpotlte-led: $*"; }

led_none()  { [ -w "$LED/trigger" ] && echo none > "$LED/trigger" 2>/dev/null; }
led_solid() {
	led_none
	echo "$1" > "$LED/multi_intensity"
	echo 255 > "$LED/brightness"
}
led_blink() {	# colour, on-ms, off-ms
	led_none
	echo "$1" > "$LED/multi_intensity"
	echo 255 > "$LED/brightness"
	echo "$2" > "$LED/delay_on"
	echo "$3" > "$LED/delay_off"
	echo timer > "$LED/trigger"
}
led_off() { led_none; echo 0 > "$LED/brightness"; }

# --- new notifications / dismissal from the Plasma session bus ---
notify_monitor() {
	while :; do
		bus=$(ls -d /run/user/*/bus 2>/dev/null | head -n1)
		if [ -z "$bus" ]; then
			sleep 5
			continue
		fi
		# this runs as root, the session bus belongs to the desktop user:
		# drop privileges for dbus-monitor or the bus refuses the connection
		uid=$(stat -c %u "$bus" 2>/dev/null)
		user=$(getent passwd "$uid" 2>/dev/null | cut -d: -f1)
		mon="dbus-monitor"
		if [ -n "$user" ] && [ "$user" != root ] && command -v setpriv >/dev/null 2>&1; then
			mon="setpriv --reuid=$uid --regid=$uid --init-groups dbus-monitor"
		fi
		$mon --address "unix:path=$bus" \
			"type='signal',interface='org.freedesktop.Notifications',member='Notify'" \
			"type='signal',interface='org.freedesktop.Notifications',member='NotificationClosed'" \
		| while IFS= read -r line; do
			case "$line" in
			*member=Notify*)
				date +%s > "$RUN/notify" ;;
			*member=NotificationClosed*)
				rm -f "$RUN/notify" ;;
			esac
		done
		# the bus went away (user logged out); retry
		sleep 5
	done
}

# --- incoming call on ModemManager (system bus) ---
call_ringing() {
	command -v busctl >/dev/null 2>&1 || return 1
	for p in $(busctl --system --no-pager tree org.freedesktop.ModemManager1 \
			2>/dev/null |
			grep -oE '/org/freedesktop/ModemManager1/Call/[0-9]+'); do
		st=$(busctl --system --no-pager get-property \
			org.freedesktop.ModemManager1 "$p" \
			org.freedesktop.ModemManager1.Call State 2>/dev/null |
			awk '{print $2}')
		# 2 = MM_CALL_STATE_RINGING_IN
		[ "$st" = "2" ] && return 0
	done
	return 1
}

# --- power saver = the active UPower power profile, not the charge level ---
profile_saver() {
	[ -f "$RUN/saver" ] && return 0
	p=$(busctl --system --no-pager get-property \
		org.freedesktop.UPower.PowerProfiles \
		/org/freedesktop/UPower/PowerProfiles \
		org.freedesktop.UPower.PowerProfiles ActiveProfile 2>/dev/null |
		sed -n 's/^s "\(.*\)"$/\1/p')
	[ "$p" = power-saver ]
}

mkdir -p "$RUN"
trap 'kill $(jobs -p) 2>/dev/null' EXIT INT TERM

notify_monitor &

# wait for the LED class device (driver may still be probing)
i=0
while [ ! -e "$LED/multi_intensity" ] && [ "$i" -lt 120 ]; do
	sleep 1
	i=$((i + 1))
done
if [ ! -e "$LED/multi_intensity" ]; then
	log "no LED at $LED, giving up"
	exit 1
fi

last_state=""
while :; do
	cap=""
	status=""
	[ -r "$BAT/capacity" ] && cap=$(cat "$BAT/capacity")
	[ -r "$BAT/status" ] && status=$(cat "$BAT/status")

	charging=false
	full=false
	case "$status" in
	Charging) charging=true ;;
	Full) charging=true; full=true ;;
	"Not charging") charging=true ;;
	esac

	low=false
	if [ -n "$cap" ] && [ "$cap" -le "$LOW_CAP" ] && [ "$charging" = false ]; then
		low=true
	fi

	notify=false
	if [ -f "$RUN/notify" ]; then
		ts=$(cat "$RUN/notify" 2>/dev/null || echo 0)
		now=$(date +%s)
		if [ $((now - ts)) -lt "$NOTIFY_TTL" ]; then
			notify=true
		else
			rm -f "$RUN/notify"
		fi
	fi

	if call_ringing; then call=true; else call=false; fi

	saver=false
	if [ "$charging" = false ] && profile_saver; then
		saver=true
	fi

	if [ "$call" = true ]; then
		state=call
	elif [ "$low" = true ]; then
		state=low
	elif [ "$notify" = true ]; then
		state=notify
	elif [ "$full" = true ]; then
		state=full
	elif [ "$charging" = true ]; then
		state=charging
	elif [ "$saver" = true ]; then
		state=saver
	else
		state=off
	fi

	# s2idle blanks the PMIC LED and the daemon caches last_state, so the
	# light would stay dark after resume. Re-apply when it went dark.
	if [ -n "$last_state" ] && [ "$last_state" != off ] &&
		[ "$(cat "$LED/trigger" 2>/dev/null)" = none ] &&
		[ "$(cat "$LED/brightness" 2>/dev/null || echo 0)" = 0 ]; then
		last_state=""
	fi

	if [ "$state" != "$last_state" ]; then
		case "$state" in
		call)     led_blink "$BLUE" 300 300 ;;
		low)      led_blink "$RED" 500 5000 ;;
		notify)   led_solid "$BLUE" ;;
		full)     led_solid "$GREEN" ;;
		charging) led_solid "$RED" ;;
		saver)    led_solid "$AMBER" ;;
		*)        led_off ;;
		esac
		log "state=$state capacity=${cap:-?} status=${status:-?}"
		last_state="$state"
	fi

	sleep 2
done