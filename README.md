# samsung-jackpotlte: mainline Linux + Nura (postmarketOS)

Mainline Linux port for the Samsung Galaxy A8 2018 (`jackpotlte`, Exynos 7885)
and a flashable Nura/postmarketOS image on top of it.

## Layout

- `mainline/` — kernel patches, config fragment, board drivers and DTS
  overlay, plus the libcamera and Plasma Camera patches
- `aports/` — postmarketOS packages: `device-samsung-jackpotlte`,
  `linux-samsung-jackpotlte`, `firmware-samsung-jackpotlte`, a
  `postmarketos-android-recovery-installer` fix (BOOT partlabel), and the
  temporary libcamera/plasma-camera builds
- `uniloader/` — uniLoader BOOT image builder and `uniLoader-jackpotlte.patch`
- `scripts/` — full recovery zip builder and initramfs embed helper
- `firmware/` — vendor blobs extracted from the device's VENDOR partition

## Building

Full rootfs + recovery zip (runs as root; needs the aarch64 cross toolchain,
`mkbootimg` and `qemu-user-static`):

```sh
sudo scripts/build-recovery-zip.sh
```

Environment overrides: `UI` (default `plasma-mobile`), `USER_NAME` (default
`user`), `PASSWORD`, `WORK`, `PMB`, `PMAPORTS`.

Kernel and BOOT image only:

```sh
mainline/build-kernel.sh
uniloader/build-boot.sh
```

`mainline/build-kernel.sh` applies `mainline/patches/`, overlays `src/` and
`dts/`, and builds the Image + DTB from `mainline/configs/jackpotlte.fragment`.

## Flashing

Only `BOOT` and `USERDATA` are written; other partitions are untouched.

```sh
adb sideload pmos-samsung-jackpotlte.zip   # recovery; writes BOOT + USERDATA
fastboot flash BOOT out/boot-uniloader.img # recovery fastbootd; BOOT only
```

Prebuilt recovery zips are on the
[releases page](https://github.com/NotAndrej/linux-samsung-jackpotlte/releases).
Packages are published in the
[jackpotlte-apk repo](https://notandrej.github.io/jackpotlte-apk/); see its
README for the repo URL and signing key.

## Known issues

- USB OTG host mode is removed: it broke MTP when enabled.
- System suspend is disabled; the device stays awake.
- Hardware video codec (MFC/JPEG/G2D), NFC firmware, and the sensor hub
  (auto-rotate) are not supported yet.
- Cameras have no colour calibration.
- microSD support is unverified.

## Firmware

`firmware/` contains proprietary Samsung vendor blobs used by Wi-Fi/BT, ABOX,
ACPM, the sensor hub, the charger and TFA9872. They are not covered by the
GPL and are not part of the kernel source. `firmware/extract-a8.sh` pulls the
same files from a mounted `VENDOR` partition or vendor dump.

## Credits

Based on sm-t510-ubuntu (https://github.com/chelovechishee/sm-t510-ubuntu), © chelovechishee, GPL-2.0.

## License

GPL-2.0 (see `LICENSE`), excluding the proprietary firmware blobs in
`firmware/`.
