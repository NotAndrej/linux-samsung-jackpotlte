#!/bin/sh
# jackpotlte performance / battery / thermal tuning.

# GPU (panfrost): keep the upper OPPs and a high ramp threshold to stay cool
for d in /sys/class/devfreq/*; do
	[ -e "$d/cur_freq" ] || continue
	name=$(cat "$d/name" 2>/dev/null)
	case "$name" in
	*gpu*|*mali*)
		echo simple_ondemand > "$d/governor" 2>/dev/null
		echo 343000000    > "$d/min_freq" 2>/dev/null
		echo 676000000    > "$d/max_freq" 2>/dev/null
		echo 60           > "$d/upthreshold" 2>/dev/null
		echo 20           > "$d/downdifferential" 2>/dev/null
		;;
	esac
done

# CPU: schedutil; cap the A73 cluster below its top OPPs to cut peak power
for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
	echo schedutil > "$g" 2>/dev/null
done

for c in /sys/devices/system/cpu/cpu[0-5]/cpufreq; do
	[ -d "$c" ] && echo 449000 > "$c/scaling_min_freq" 2>/dev/null
done
for c in /sys/devices/system/cpu/cpu[6-7]/cpufreq; do
	[ -d "$c" ] && echo 936000 > "$c/scaling_min_freq" 2>/dev/null
	[ -d "$c" ] && echo 1560000 > "$c/scaling_max_freq" 2>/dev/null
done

# I/O scheduler for eMMC
for q in /sys/block/mmcblk*/queue/scheduler; do
	echo mq-deadline > "$q" 2>/dev/null
done

# zram-friendly VM
[ -w /proc/sys/vm/swappiness ] && echo 100 > /proc/sys/vm/swappiness