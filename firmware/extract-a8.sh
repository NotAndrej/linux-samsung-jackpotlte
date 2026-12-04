#!/bin/sh
# Collect the jackpotlte (Galaxy A8 2018) blobs the drivers load from
# /lib/firmware and /vendor. Point SRC at a mounted VENDOR partition
# (p26) or an extracted vendor tree.
#
#   SRC=/run/media/x/VENDOR firmware/extract-a8.sh
#   SRC=~/vendor-dump OUT=./firmware firmware/extract-a8.sh
#
# Per-device values (Wi-Fi MAC, BT address) are NOT copied: they live in
# /efs on the phone and must stay unique to it.
set -eu
SRC=${SRC:?set SRC to a mounted VENDOR partition or vendor tree}
OUT=${OUT:-$(cd "$(dirname "$0")" && pwd)}
mkdir -p "$OUT"

n=0
copy() {
	for f in "$@"; do
		[ -f "$f" ] || continue
		cp -v "$f" "$OUT/$(basename "$f")"
		n=$((n + 1))
	done
}

# Wi-Fi/BT firmware + calibration (SCSC / Maxwell)
copy "$SRC"/etc/wifi/mx140*.bin \
     "$SRC"/etc/wifi/mx140*.hcf \
     "$SRC"/vendor/etc/wifi/mx140*.bin \
     "$SRC"/vendor/etc/wifi/mx140*.hcf

# Audio DSP (ABOX)
copy "$SRC"/firmware/calliope_sram.bin \
     "$SRC"/firmware/calliope_dram.bin \
     "$SRC"/vendor/firmware/calliope_sram.bin \
     "$SRC"/vendor/firmware/calliope_dram.bin

# ACPM DVFS plugin (Samsung's GPL tree also ships it)
copy "$SRC"/exynos7885_acpm_fvp.fw \
     "$SRC"/firmware/exynos7885_acpm_fvp.fw \
     "$SRC"/vendor/firmware/exynos7885_acpm_fvp.fw

[ "$n" -gt 0 ] || { echo "no blobs found under $SRC" >&2; exit 1; }
echo "copied $n blob(s) to $OUT"