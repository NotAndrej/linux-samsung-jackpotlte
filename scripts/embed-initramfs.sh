#!/bin/sh
# Embed the initramfs in uniLoader and replace /boot/boot.img inside a
# postmarketOS recovery zip.
#
# uniLoader's CONFIG_RAMDISK_NO_COPY path does not hand the kernel a usable
# ramdisk on this device, and the kernel package cannot embed it: the initramfs
# is generated later, by mkinitfs. So rebuild uniLoader with the initramfs
# embedded and stream-repack the zip's rootfs (only /boot/boot.img changes, so
# the whole rootfs is never unpacked).
#
# Usage: scripts/embed-initramfs.sh <recovery.zip>
set -eu

ZIP=${1:?usage: $0 <recovery.zip>}
T=$(cd "$(dirname "$0")/.." && pwd)
KP="$T/aports/device/testing/linux-samsung-jackpotlte/APKBUILD"
UNI_COMMIT=$(sed -n 's/^_uni_commit="\(.*\)"/\1/p' "$KP")
[ -n "$UNI_COMMIT" ] || { echo "$0: no _uni_commit in $KP" >&2; exit 1; }
: "${CROSS_COMPILE:=aarch64-linux-gnu-}"
: "${TMPDIR:=/var/tmp}"

TD=$(mktemp -d "$TMPDIR/embed-initramfs.XXXXXX")
trap 'rm -rf "$TD"' EXIT

unzip -o -q "$ZIP" rootfs.tar.gz -d "$TD"
tar -xzf "$TD/rootfs.tar.gz" -C "$TD" ./boot/vmlinuz ./boot/initramfs
V="$TD/boot/vmlinuz"
I="$TD/boot/initramfs"
[ -f "$V" ] && [ -f "$I" ] || { echo "$0: zip has no /boot/vmlinuz or /boot/initramfs" >&2; exit 1; }

# Split the Image and DTB back out of the uniLoader blob
python3 - "$V" "$TD" <<'PY'
import struct, sys
d = open(sys.argv[1], "rb").read()
i = d.find(b"ARM\x64")
assert i > 56, "no arm64 Image in vmlinuz"
start = i - 56
j = start
while True:
	j = d.find(b"\xd0\x0d\xfe\xed", j)
	if j < 0:
		raise SystemExit("no dtb in vmlinuz")
	tot = struct.unpack(">I", d[j + 4:j + 8])[0]
	if 512 <= tot <= 0x200000 and j + tot <= len(d):
		break
	j += 4
open(sys.argv[2] + "/Image", "wb").write(d[start:j])
open(sys.argv[2] + "/dtb", "wb").write(d[j:j + tot])
PY

SRC="$TD/uni"; mkdir "$SRC"
curl -fsSL "https://github.com/ivoszbg/uniLoader/archive/$UNI_COMMIT.tar.gz" \
	| tar -xz -C "$SRC" --strip-components=1
(cd "$SRC" && patch -p1 --forward --no-backup-if-mismatch \
	< "$T/uniloader/uniLoader-jackpotlte.patch" >/dev/null)
mkdir -p "$SRC/blob"
cp "$TD/Image" "$SRC/blob/Image"
cp "$TD/dtb" "$SRC/blob/dtb"
cp "$I" "$SRC/blob/ramdisk"
make -C "$SRC" ARCH=aarch64 CROSS_COMPILE="$CROSS_COMPILE" jackpotlte_defconfig >/dev/null
make -C "$SRC" ARCH=aarch64 CROSS_COMPILE="$CROSS_COMPILE" -j"$(nproc)" >/dev/null
mkbootimg --kernel "$SRC/uniLoader" --base 0x10000000 --pagesize 2048 \
	--kernel_offset 0x00008000 --ramdisk_offset 0x01000000 \
	--tags_offset 0x00000100 --header_version 1 -o "$TD/new-boot.img"

# Stream-repack: copy every member, but swap ./boot/boot.img for the new one.
python3 - "$TD/rootfs.tar.gz" "$TD/rootfs-new.tar.gz" "$TD/new-boot.img" <<'PY'
import tarfile, sys
src, dst, newboot = sys.argv[1], sys.argv[2], sys.argv[3]
want = {"./boot/boot.img", "boot/boot.img"}
with tarfile.open(src, "r|gz") as ti, tarfile.open(dst, "w|gz") as to:
	for m in ti:
		if m.name in want:
			m.size = __import__("os").path.getsize(newboot)
			with open(newboot, "rb") as f:
				to.addfile(m, f)
		elif m.isfile():
			to.addfile(m, ti.extractfile(m))
		else:
			to.addfile(m)
PY

mv "$TD/rootfs-new.tar.gz" "$TD/rootfs.tar.gz"
rm -f "$V" "$I"
(cd "$TD" && zip -0 -q "$ZIP" rootfs.tar.gz)
echo "$0: embedded the initramfs into $ZIP"
