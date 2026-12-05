#!/bin/sh
# Build the BOOT-partition image for samsung-jackpotlte with uniLoader.
#
# uniLoader (https://github.com/ivoszbg/uniLoader) is used instead of the
# minimal S-Boot wrapper: it draws an on-screen console (boot debugging) and
# loads the arm64 Image via its header, so the kernel is not capped at the
# wrapper's fixed 32 MiB copy. The Image, dtb and initramfs are embedded in
# the loader; only BOOT is written when flashing.
#
# Env overrides:
#   KERNEL_SRC     kernel build tree        (default ../src/linux-7.3)
#   IMAGE          raw Image                (default $KERNEL_SRC/arch/arm64/boot/Image)
#   DTB            board dtb                (default $KERNEL_SRC/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte.dtb)
#   INITRAMFS      cpio.gz                  (default ../alpine/out/initrd.cpio.gz)
#   OUT            output                   (default ../out/boot-uniloader.img)
#   UNI_REPO/UNI_COMMIT/UNI_SRC             uniLoader source
#   CROSS_COMPILE  (default aarch64-linux-gnu-)
set -eu

M=$(cd "$(dirname "$0")" && pwd)
T=$(dirname "$M")
K=${KERNEL_SRC:-$T/src/linux-7.3}
IMAGE=${IMAGE:-$K/arch/arm64/boot/Image}
DTB=${DTB:-$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte.dtb}
INITRAMFS=${INITRAMFS:-$T/alpine/out/initrd.cpio.gz}
OUT=${OUT:-$T/out/boot-uniloader.img}
UNI_REPO=${UNI_REPO:-https://github.com/ivoszbg/uniLoader}
UNI_COMMIT=${UNI_COMMIT:-667b7696e7fbf6921196a16fac4db17c3447f6dc}
UNI_SRC=${UNI_SRC:-$T/out/uniloader}
CROSS=${CROSS_COMPILE:-aarch64-linux-gnu-}
PATCH=$M/uniLoader-jackpotlte.patch

for f in "$IMAGE" "$DTB" "$INITRAMFS"; do
	[ -f "$f" ] || { echo "missing input: $f" >&2; exit 1; }
done

# uniLoader at the pinned commit + our splash patch
[ -d "$UNI_SRC/.git" ] || git clone "$UNI_REPO" "$UNI_SRC"
git -C "$UNI_SRC" checkout -q "$UNI_COMMIT"
git -C "$UNI_SRC" checkout -q -- .
git -C "$UNI_SRC" apply "$PATCH"

mkdir -p "$UNI_SRC/blob"
cp "$IMAGE" "$UNI_SRC/blob/Image"
cp "$DTB" "$UNI_SRC/blob/dtb"
cp "$INITRAMFS" "$UNI_SRC/blob/ramdisk"

make -C "$UNI_SRC" ARCH=aarch64 CROSS_COMPILE="$CROSS" jackpotlte_defconfig
make -C "$UNI_SRC" ARCH=aarch64 CROSS_COMPILE="$CROSS" -j"$(nproc)"

mkdir -p "$(dirname "$OUT")"
mkbootimg --kernel "$UNI_SRC/uniLoader" --base 0x10000000 --pagesize 2048 \
	--kernel_offset 0x00008000 --ramdisk_offset 0x01000000 \
	--tags_offset 0x00000100 --header_version 1 -o "$OUT"

SZ=$(stat -c %s "$OUT")
echo "boot.img: $OUT ($SZ bytes)"
[ "$SZ" -lt 33554432 ] || { echo "ERROR: does not fit the 32 MiB BOOT partition" >&2; exit 1; }
