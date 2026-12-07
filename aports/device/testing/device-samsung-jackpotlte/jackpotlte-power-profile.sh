#!/bin/sh
# Map the active system power profile to the CPU and GPU (devfreq) governors.
#
# The profile comes from power-profiles-daemon over D-Bus
# (org.freedesktop.UPower.PowerProfiles ActiveProfile); the same interface is
# used by both Plasma Mobile and Phosh, so this is UI-independent.
#
#   performance  performance
#   balanced     schedutil (CPU) / simple_ondemand (GPU)
#   power-saver  powersave
set -u

cpu_gov() {
	case "$1" in
	performance) echo performance ;;
	power-saver) echo powersave ;;
	*)           echo schedutil ;;
	esac
}
gpu_gov() {
	case "$1" in
	performance) echo performance ;;
	power-saver) echo powersave ;;
	*)           echo simple_ondemand ;;
	esac
}

active_profile() {
	p=$(busctl --system --no-pager get-property \
		org.freedesktop.UPower.PowerProfiles \
		/org/freedesktop/UPower/PowerProfiles \
		org.freedesktop.UPower.PowerProfiles ActiveProfile 2>/dev/null |
		sed -n 's/^s "\(.*\)"$/\1/p')
	[ -n "$p" ] && echo "$p" || echo balanced
}

apply() {
	p="$1"
	cg=$(cpu_gov "$p")
	gg=$(gpu_gov "$p")
	for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
		[ -w "$c" ] && echo "$cg" > "$c" 2>/dev/null
	done
	for g in /sys/class/devfreq/*/governor; do
		[ -w "$g" ] && echo "$gg" > "$g" 2>/dev/null
	done
}

last=""
while :; do
	p=$(active_profile)
	if [ "$p" != "$last" ]; then
		apply "$p"
		last="$p"
	fi
	sleep 2
done
