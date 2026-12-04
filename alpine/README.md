# Bare Alpine on the Galaxy A8 (jackpotlte)

Bring-up path: mainline kernel + a busybox initramfs, with a plain Alpine ext4
as the root filesystem on the **USERDATA** partition (`/dev/mmcblk0p29`). No
OpenRC; `/etc/inittab` + `/etc/rc.local` only.

This is what produced a working `jackpotlte:~#` on the serial console with
DSI-1 at 1080x2220 and `fastfetch` running.

## USB device mode

USB on this phone is gated by the **S2MU004** companion PMIC, which mainline
does not drive. Two of its I2C functions must be brought up before the dwc3
peripheral can enumerate:

| block | bus (mainline) | addr | job |
|-------|----------------|------|-----|
| USB-PD/CC | `i2c_0` `0x13830000` | `0x3c` | gates VBUS to the connector |
| MUIC      | `i2c_1` `0x13840000` | `0x3d` | D+/D- analogue switch |

* `initrd/pdpoke.c` — vendor USB-C `reg_init` (CC OCP, `SET_RD`/`SET_RP`,
  `RpRd`/`CC12` reset), then normal mode (`PLUG_CTRL_PORT=0x23` DRP/Rp180,
  clear `PD_CTRL` LPM), then a forced UFP + manual-Rd fallback.
* `initrd/muicinit.c` — USB-C `reg_init` and closes the D+/D- switch
  (`SW_CTRL=0x26`, i.e. `MANSW_USB` = DM/DP->USB + Vbus->Charger).

Nothing else is needed: mainline's `phy-exynos5-usbdrd` already forces
BVALID/VBUSVALID in `exynos850_usbdrd_utmi_init` when the PHY has no Type-C role
switch, and dwc3 runs in `dr_mode = "peripheral"`.

`initrd/usbnet.sh` then builds a configfs RNDIS (`usb0`, 172.16.42.2/24) + ACM
(`ttyGS0`) gadget and binds the UDC. Note: read the UDC with
`ls /sys/class/udc`, **not** `cat` — it is a directory, and `cat` yields an
empty string so the gadget silently never binds.

Host side:

```sh
sudo ip addr add 172.16.42.1/24 dev <rndis-iface>
picocom -b 115200 /dev/ttyACM0     # -> root shell on ttyGS0
```

## Build

```sh
alpine/make-boot.sh          # -> alpine/out/boot-alpine.img
```

Needs the kernel `Image` + `exynos7885-jackpotlte.dtb` already built (see
`mainline/`), a `minimal_sboot_wrapper` checkout, and an Alpine aarch64
minirootfs tarball.

## Flash (BOOT only; never bootloaders/EFS/recovery/persist/GPT)

```sh
fastboot flash BOOT alpine/out/boot-alpine.img
# or
heimdall flash --BOOT alpine/out/boot-alpine.img
```

USERDATA holds the ext4 root. On each boot the initramfs re-stages the USB
scripts into it, so a BOOT flash alone is enough to update the bring-up.

## TODO

The I2C pokes should become a proper `s2mu004` MUIC + USB-PD/CC driver with a
`usb_role_switch`, so the userspace staging and the raw register writes can go.
Still to port: `sec_ts` touch, charger/fuel-gauge, ABOX + TFA9872 audio.
