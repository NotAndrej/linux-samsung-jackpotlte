#!/bin/sh
# Reproduce the flashable Nura/postmarketOS recovery zip for samsung-jackpotlte.
#
# Runs pmbootstrap against a pmaports checkout with our packages overlaid, then
# builds the rootfs and the Android recovery zip. The BOOT image is built
# separately by uniloader/build-boot.sh and flashed to BOOT.
#
# Needs root (chroot) and qemu-user-static (aarch64 binfmt). Run via pkexec:
#     pkexec scripts/build-recovery-zip.sh
#
# Env:
#   WORK       pmbootstrap work dir         (default /var/tmp/pmb-work)
#   PMB        pmbootstrap checkout         (default /var/tmp/pmbootstrap)
#   PMAPORTS   pmaports clone               (default $WORK/pmaports)
#   PMB_UI     UI package                   (default plasma-mobile)
#   USER_NAME  on-device user               (default nura)
#   PASSWORD   on-device password           (default 147147, change it!)
set -eu

T=$(cd "$(dirname "$0")/.." && pwd)
WORK=${WORK:-/var/tmp/pmb-work}
PMB=${PMB:-/var/tmp/pmbootstrap}
PMAPORTS=${PMAPORTS:-$WORK/pmaports}
UI=${PMB_UI:-plasma-mobile}
USER_NAME=${USER_NAME:-nura}
PASSWORD=${PASSWORD:-147147}
CONF=$WORK/pmbootstrap.cfg

[ "$(id -u)" = 0 ] || { echo "run as root: pkexec $0" >&2; exit 1; }
[ -f "$PMB/pmbootstrap.py" ] || { echo "no pmbootstrap at $PMB (clone it or set PMB)" >&2; exit 1; }
if [ ! -x /usr/bin/qemu-aarch64-static ]; then
	dnf -y install qemu-user-static || true
fi

run() {
	python3 "$PMB/pmbootstrap.py" --as-root --config "$CONF" \
		--work "$WORK" --aports "$PMAPORTS" "$@"
}

# pmaports with the Nura remote, plus our packages layered in
if [ ! -d "$PMAPORTS/.git" ]; then
	git clone --depth=1 \
		https://gitlab.postmarketos.org/postmarketOS/pmaports.git "$PMAPORTS"
fi
git -C "$PMAPORTS" remote set-url origin https://gitlab.nura.eco/nura/pmaports.git

# the archived jackpotlte packages would clash with ours
rm -rf "$PMAPORTS"/device/archived/device-samsung-jackpotlte \
       "$PMAPORTS"/device/archived/linux-samsung-jackpotlte
# ours
rm -rf "$PMAPORTS"/device/testing/device-samsung-jackpotlte \
       "$PMAPORTS"/device/testing/linux-samsung-jackpotlte \
       "$PMAPORTS"/device/testing/firmware-samsung-jackpotlte
cp -r "$T"/aports/device/testing/device-samsung-jackpotlte \
      "$T"/aports/device/testing/linux-samsung-jackpotlte \
      "$T"/aports/device/testing/firmware-samsung-jackpotlte \
      "$PMAPORTS"/device/testing/
# BOOT (uppercase) fix for the recovery installer
mkdir -p "$PMAPORTS"/main
rm -rf "$PMAPORTS"/main/postmarketos-android-recovery-installer
cp -r "$T"/aports/main/postmarketos-android-recovery-installer "$PMAPORTS"/main/

# config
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

# drop the cached repo tarball (constant URL) so the current commit is fetched
rm -f "$WORK"/cache_distfiles/linux-samsung-jackpotlte-main.tar.gz

run checksum linux-samsung-jackpotlte
run build --force linux-samsung-jackpotlte
run build --force device-samsung-jackpotlte
run build --force firmware-samsung-jackpotlte
run install --android-recovery-zip --recovery-install-partition USERDATA \
	--password "$PASSWORD"
run export

echo
echo "recovery zip: $WORK/chroot_buildroot_aarch64/var/lib/postmarketos-android-recovery-installer/pmos-samsung-jackpotlte.zip"
echo "boot image:   build it with uniloader/build-boot.sh, flash to BOOT"
