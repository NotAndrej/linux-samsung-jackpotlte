#!/bin/sh
# Build the flashable Nura/postmarketOS Android recovery zip for
# samsung-jackpotlte: overlay this repo's aports onto a pmaports checkout and
# run pmbootstrap (checksum, build kernel/device/firmware, recovery-zip install).
#
# Run as root, e.g. "sudo scripts/build-recovery-zip.sh". Needs the aarch64
# cross toolchain, mkbootimg, and qemu-user-static for the aarch64 chroot.
#
# Env (defaults are repo-relative; override as needed):
#   WORK       pmbootstrap work dir   (default $T/out/pmb-work)
#   PMB        pmbootstrap checkout   (default $T/out/pmbootstrap, cloned if absent)
#   PMAPORTS   pmaports checkout      (default $WORK/pmaports, cloned if absent)
#   UI         UI package             (default plasma-mobile)
#   USER_NAME  on-device user         (default user)
#   PASSWORD   on-device password     (default 147147)
set -eu

T=$(cd "$(dirname "$0")/.." && pwd)
WORK=${WORK:-$T/out/pmb-work}
PMB=${PMB:-$T/out/pmbootstrap}
PMAPORTS=${PMAPORTS:-$WORK/pmaports}
UI=${UI:-plasma-mobile}
USER_NAME=${USER_NAME:-user}
PASSWORD=${PASSWORD:-147147}
CONF=$WORK/pmbootstrap.cfg

[ "$(id -u)" = 0 ] || { echo "$0: run as root (sudo $0)" >&2; exit 1; }

if [ ! -f "$PMB/pmbootstrap.py" ]; then
	git clone --depth=1 https://gitlab.nura.eco/nura/pmbootstrap.git "$PMB"
fi
if [ ! -d "$PMAPORTS/.git" ]; then
	git clone --depth=1 https://gitlab.nura.eco/nura/pmaports.git "$PMAPORTS"
fi

run() {
	python3 "$PMB/pmbootstrap.py" --as-root --config "$CONF" \
		--work "$WORK" --aports "$PMAPORTS" "$@"
}

# archived jackpotlte packages would clash with ours
rm -rf "$PMAPORTS"/device/archived/device-samsung-jackpotlte \
       "$PMAPORTS"/device/archived/linux-samsung-jackpotlte
rm -rf "$PMAPORTS"/device/testing/device-samsung-jackpotlte \
       "$PMAPORTS"/device/testing/linux-samsung-jackpotlte \
       "$PMAPORTS"/device/testing/firmware-samsung-jackpotlte
cp -r "$T"/aports/device/testing/device-samsung-jackpotlte \
      "$T"/aports/device/testing/linux-samsung-jackpotlte \
      "$T"/aports/device/testing/firmware-samsung-jackpotlte \
      "$PMAPORTS"/device/testing/
rm -rf "$PMAPORTS"/main/postmarketos-android-recovery-installer
cp -r "$T"/aports/main/postmarketos-android-recovery-installer "$PMAPORTS"/main/
rm -rf "$PMAPORTS"/temp/libcamera "$PMAPORTS"/temp/plasma-camera
cp -r "$T"/aports/temp/libcamera "$T"/aports/temp/plasma-camera "$PMAPORTS"/temp/

# track the latest stable kernel release (kernel.org)
_lin=$PMAPORTS/device/testing/linux-samsung-jackpotlte/APKBUILD
_kv=$(curl -fsSL https://www.kernel.org/releases.json 2>/dev/null \
	| python3 -c 'import sys,json;d=json.load(sys.stdin);print(next(r["version"] for r in d["releases"] if r["moniker"]=="stable"))' 2>/dev/null) || true
if [ -n "${_kv:-}" ]; then
	_km=${_kv%%.*}
	sed -i "s|^pkgver=.*|pkgver=$_kv|" "$_lin"
	sed -i "s|/kernel/v[0-9][0-9]*\.x/|/kernel/v$_km.x/|" "$_lin"
	echo "kernel: latest stable = $_kv"
fi

mkdir -p "$WORK"
touch "$CONF"
[ -f "$WORK/version" ] || echo 9 > "$WORK/version"
run config device samsung-jackpotlte
run config ui "$UI"
run config kernel samsung-jackpotlte
run config service_manager default
run config user "$USER_NAME"
run config hostname jackpotlte
run config ccache_size 2G
run config jobs "$(nproc)"

# constant GitHub archive URL: drop the cached tarball so the current commit is used
rm -f "$WORK"/cache_distfiles/linux-samsung-jackpotlte-main.tar.gz

run checksum linux-samsung-jackpotlte
run checksum device-samsung-jackpotlte
run checksum firmware-samsung-jackpotlte
run build --force linux-samsung-jackpotlte
run build --arch aarch64 --force libcamera
run build --arch aarch64 --force plasma-camera
run build --force device-samsung-jackpotlte
run build --force firmware-samsung-jackpotlte
run install --android-recovery-zip --recovery-install-partition USERDATA \
	--password "$PASSWORD"

# The kernel package cannot embed the initramfs (mkinitfs makes it later) and
# uniLoader's CONFIG_RAMDISK_NO_COPY path does not work here, so embed it now.
_zip=$(find "$WORK" -name 'pmos-samsung-jackpotlte.zip' -print -quit)
[ -n "$_zip" ] || { echo "$0: no recovery zip to embed" >&2; exit 1; }
sh "$T/scripts/embed-initramfs.sh" "$_zip"

run export

echo "recovery zip:"
find "$WORK" -name 'pmos-samsung-jackpotlte.zip' -print
