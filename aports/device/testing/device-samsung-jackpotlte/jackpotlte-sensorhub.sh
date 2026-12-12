#!/bin/sh
# The hub driver is built-in and probes before the rootfs is mounted, so its
# request_firmware() fails at boot; bind it again now that /lib/firmware exists.
drv=/sys/bus/spi/drivers/sensorhub
for d in /sys/bus/spi/devices/*; do
	[ -e "$d" ] || continue
	[ -e "$d/driver" ] && continue
	printf '%s\n' "${d##*/}" > "$drv/bind" 2>/dev/null
done