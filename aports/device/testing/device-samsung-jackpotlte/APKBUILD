# Based on the archived device-samsung-jackpotlte package.
maintainer="NotAndrej <notandrej@users.noreply.github.com>"
pkgname=device-samsung-jackpotlte
pkgdesc="Samsung Galaxy A8 (2018), mainline kernel"
pkgver=0.1
pkgrel=0
url="https://github.com/NotAndrej/linux-samsung-jackpotlte"
license="MIT"
arch="aarch64"
options="!check !archcheck"
depends="postmarketos-base linux-samsung-jackpotlte mkbootimg"
makedepends="devicepkg-dev"
source="deviceinfo"
subpackages="$pkgname-nonfree-firmware:nonfree_firmware"

build() {
	devicepkg_build $startdir $pkgname
}

package() {
	devicepkg_package $startdir $pkgname
}

nonfree_firmware() {
	pkgdesc="Non-free firmware for the Samsung Galaxy A8 (2018)"
	depends="firmware-samsung-jackpotlte"
	mkdir "$subpkgdir"
}

sha512sums="4f075e230dd29f270d13b37c9b6517e56a7f5ac9764b9876c036ba6da186a131592004d1a64a75efeb0b04a843ccc4177900ef687f59fd81f47b377f4d918a28  deviceinfo"