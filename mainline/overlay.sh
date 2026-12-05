#!/bin/sh
# Overlay the jackpotlte board-specific kernel changes on a tree that already
# has mainline/patches/0*.patch applied. Idempotent.
# Usage: mainline/overlay.sh <kernel-tree>
set -eu
K=${1:?usage: overlay.sh <kernel-tree>}
M=$(cd "$(dirname "$0")" && pwd)

# DECON driver with the A8 scanout trigger and optional backlight
cp "$M/src/exynos7885-decon.c" "$K/drivers/gpu/drm/tiny/exynos7885-decon.c"

# A8 display nodes (framebuffer geometry + DECON enable)
cp "$M/dts/exynos7885-jackpotlte-display.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-display.dtsi"

# A8 Wi-Fi/BT: SCSC WLBT node, MIF shared-memory region and the PMIC rails
cp "$M/dts/exynos7885-jackpotlte-wifibt.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-wifibt.dtsi"

# Touch: Samsung S6SY761 (not the T510's STM FTS). Device-id command, relaxed
# boot/fw checks, TOUCH|PALM|WET touch-function, sensing enabled at probe.
cp "$M/src/s6sy761.c" "$K/drivers/input/touchscreen/s6sy761.c"

INC='#include "exynos7885-jackpotlte-display.dtsi"'
DTS="$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte.dts"
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"

# USB-C: S2MU004 MUIC (D+/D- switch + OTG boost) and the PD/CC block that
# drives the dwc3 role switch
cp "$M/src/s2mu004-typec.c" "$K/drivers/usb/typec/s2mu004-typec.c"

KCONFIG="$K/drivers/usb/typec/Kconfig"
grep -q 'TYPEC_S2MU004' "$KCONFIG" || sed -i '/^config TYPEC_STUSB160X/i\
config TYPEC_S2MU004\
\ttristate "Samsung S2MU004 Type-C MUIC and CC controller driver"\
\tdepends on I2C\
\tdepends on USB_ROLE_SWITCH || !USB_ROLE_SWITCH\
\thelp\
\t  Say Y here if the USB-C port of the Samsung S2MU004 is to follow\
\t  the CC controller: it sets the USB role switch dwc3 is bound to and\
\t  turns the OTG boost on for a device on the port.\
\n' "$KCONFIG"

MAKEFILE="$K/drivers/usb/typec/Makefile"
grep -q 'TYPEC_S2MU004' "$MAKEFILE" || sed -i '/TYPEC_S2MM005/a obj-$(CONFIG_TYPEC_S2MU004)\t+= s2mu004-typec.o' "$MAKEFILE"

INC='#include "exynos7885-jackpotlte-wifibt.dtsi"'
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"
