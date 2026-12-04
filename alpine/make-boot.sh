#!/bin/bash
# Build boot-alpine.img for the Galaxy A8 (jackpotlte).
#
# The ramdisk is a busybox initramfs that:
#   - pokes the S2MU004 USB-PD/CC block (@0x3c, i2c_0) and MUIC (@0x3d, i2c_1)
#     so the connector data/VBUS path comes up (see initrd/*.c),
#   - mounts the Alpine ext4 root on USERDATA (/dev/mmcblk0p29),
#   - stages rc.local/usbnet.sh + the helpers into that root (so it persists),
#   - switch_roots into /sbin/init.
#
# Env:
#   KERNEL_SRC         kernel build tree        (default ../src/linux-7.3)
#   WRAPPER            minimal_sboot_wrapper    (default ../mainline/minimal_sboot_wrapper)
#   ALPINE_MINIROOTFS  Alpine aarch64 minirootfs tarball (for busybox + musl)
#   CROSS_COMPILE      (default aarch64-linux-gnu-)
set -euo pipefail

M=$(cd "$(dirname "$0")" && pwd)
T=$(dirname "$M")
K=${KERNEL_SRC:-$T/src/linux-7.3}
W=${WRAPPER:-$T/mainline/minimal_sboot_wrapper}
MR=${ALPINE_MINIROOTFS:-/var/tmp/alpine-minirootfs-3.25.0-aarch64.tar.gz}
CROSS=${CROSS_COMPILE:-aarch64-linux-gnu-}
O=$M/out
I=$O/initrd
DTB=exynos/exynos7885-jackpotlte.dtb
CMDLINE="console=tty0 loglevel=8 rootwait clk_ignore_unused"

rm -rf "$I"
mkdir -p "$I/bin" "$I/lib" "$I"/{dev,proc,sys,newroot}

tar -xOf "$MR" ./bin/busybox > "$I/bin/busybox"
tar -xOf "$MR" ./lib/ld-musl-aarch64.so.1 > "$I/lib/ld-musl-aarch64.so.1"
chmod +x "$I/bin/busybox" "$I/lib/ld-musl-aarch64.so.1"

for c in pdpoke muicinit regdump; do
	"${CROSS}gcc" -ffreestanding -nostdlib -static -O2 -fno-stack-protector \
		-Wl,-e,_start -o "$I/$c" "$M/initrd/$c.c"
done
cp "$M/initrd/init" "$M/initrd/usbnet.sh" "$M/initrd/rc.local" "$I/"
chmod +x "$I/init"

(cd "$I" && find . | cpio -o -H newc -R 0:0 --quiet | gzip -9) > "$O/initrd.cpio.gz"
RD=$(stat -c %s "$O/initrd.cpio.gz")

make -s -C "$W" clean >/dev/null 2>&1 || true
make -s -C "$W" \
	CCPREFIX="$CROSS" \
	KERNEL_PATH="$K/arch/arm64/boot/Image" \
	DTB_PATH="$K/arch/arm64/boot/dts/$DTB" \
	CMDLINE="$CMDLINE" \
	KERNEL_LOAD=0xA0000000 \
	INITRD_START=0x89000000 \
	INITRD_END=$(printf '0x%x' $((0x89000000 + RD))) >/dev/null

mkbootimg --kernel "$W/wrapped_kernel" --ramdisk "$O/initrd.cpio.gz" \
	--cmdline "$CMDLINE" --base 0x10000000 --pagesize 2048 \
	--kernel_offset 0x00008000 --ramdisk_offset 0x01000000 \
	--tags_offset 0x00000100 --header_version 1 -o "$O/boot-alpine.img"

ls -la "$O/boot-alpine.img"
