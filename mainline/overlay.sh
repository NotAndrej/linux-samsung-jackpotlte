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

# Touch: Samsung S6SY761 (not the T510's STM FTS). Device-id command, relaxed
# boot/fw checks, TOUCH|PALM|WET touch-function, sensing enabled at probe.
cp "$M/src/s6sy761.c" "$K/drivers/input/touchscreen/s6sy761.c"

INC='#include "exynos7885-jackpotlte-display.dtsi"'
DTS="$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte.dts"
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"
