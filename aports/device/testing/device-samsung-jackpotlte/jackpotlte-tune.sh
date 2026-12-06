#!/bin/sh
# jackpotlte performance / battery tuning.

# GPU (panfrost): stock 343..1100 MHz; ramp at 20 % and stay up (5 %
# differential) so bursty compositing is not stuck waiting for the clock
for d in /sys/class/devfreq/*; do
	[ -e "$d/cur_freq" ] || continue
	name=$(cat "$d/name" 2>/dev/null)
	case "$name" in
	*gpu*|*mali*)
		echo simple_ondemand > "$d/governor" 2>/dev/null
		echo 343000000    > "$d/min_freq" 2>/dev/null
		echo 1100000000   > "$d/max_freq" 2>/dev/null
		echo 20           > "$d/upthreshold" 2>/dev/null
		echo 5            > "$d/downdifferential" 2>/dev/null
		;;
	esac
done

# CPU: schedutil across the full range
for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
	echo schedutil > "$g" 2>/dev/null
done

# stock floors: A53 (cpu0-5) 449 MHz, A73 (cpu6-7) 936 MHz
for c in /sys/devices/system/cpu/cpu[0-5]/cpufreq; do
	[ -d "$c" ] && echo 449000 > "$c/scaling_min_freq" 2>/dev/null
done
for c in /sys/devices/system/cpu/cpu[6-7]/cpufreq; do
	[ -d "$c" ] && echo 936000 > "$c/scaling_min_freq" 2>/dev/null
done

# I/O scheduler for eMMC
for q in /sys/block/mmcblk*/queue/scheduler; do
	echo mq-deadline > "$q" 2>/dev/null
done

# zram-friendly VM
[ -w /proc/sys/vm/swappiness ] && echo 100 > /proc/sys/vm/swappiness