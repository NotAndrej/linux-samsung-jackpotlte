#!/bin/sh
# Bring up the SCSC (Maxwell) Bluetooth controller of the Galaxy A8 (2018) as
# hci0.
#
# The driver is a client of the WLBT core (drivers/misc/samsung/scsc_bt) and
# speaks HCI over the core's shared-memory H4 transfer ring, not over a UART:
# the HCI device is only registered when userspace says the firmware can be
# read, through /sys/module/scsc_bt/parameters/enable.
#
# The BT service must be handed a non-zero device address before it starts.
# With the all-zero address it gets when no address is available the WLBT
# firmware watchdog fires (panic 0x1068) and takes Wi-Fi down with it; SCSC
# auto-recovery is off, so the core then refuses to restart until a reboot.
# Stock keeps the address on the EFS partition (/efs/bluetooth/bt_addr);
# when EFS is not mounted one is generated once and kept under /var/lib.
set -eu

p=/sys/module/scsc_bt/parameters
[ -d "$p" ] || exit 0

is_addr() { echo "$1" | grep -qiE '^([0-9a-f]{2}:){5}[0-9a-f]{2}$'; }

addr=
[ -r /efs/bluetooth/bt_addr ] && addr=$(tr -d '[:space:]' < /efs/bluetooth/bt_addr)
is_addr "$addr" || addr=$(cat /var/lib/jackpotlte/bt_addr 2>/dev/null || :)
if ! is_addr "$addr"; then
	# random, unicast, locally administered
	hex=$(od -An -tx1 -N6 /dev/urandom | tr -d ' \n')
	h0=$(printf %s "$hex" | cut -c1-2)
	b0=$(printf '%02x' $(( (0x$h0 | 2) & 254 )))
	hex=$(printf %s "$b0$(printf %s "$hex" | cut -c3-12)")
	addr=$(printf %s "$hex" | sed -E 's/(..)/\1:/g; s/:$//')
	mkdir -p /var/lib/jackpotlte
	printf '%s\n' "$addr" > /var/lib/jackpotlte/bt_addr
fi

# NAP:UAP:LAP, byte 0 most significant, as the driver splits the value
printf '0x%s\n' "$(echo "$addr" | tr -d ':')" > "$p/bluetooth_address"

# Registers hci0. The driver reschedules the work on the Maxwell core probe,
# so the order against the WLBT probe does not matter.
echo 1 > "$p/enable"
