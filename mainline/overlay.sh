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

# A8 Wi-Fi/BT: SCSC WLBT node, MIF shared-memory region and the PMIC rails
cp "$M/dts/exynos7885-jackpotlte-wifibt.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-wifibt.dtsi"

# Touch: Samsung S6SY761 (not the T510's STM FTS). Device-id command, relaxed
# boot/fw checks, TOUCH|PALM|WET touch-function, sensing enabled at probe.
cp "$M/src/s6sy761.c" "$K/drivers/input/touchscreen/s6sy761.c"

INC='#include "exynos7885-jackpotlte-display.dtsi"'
DTS="$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte.dts"
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"

# microSD: MMC2 host (gpf4 data, gpa0-7 card detect, LDO2/LDO35 rails)
cp "$M/dts/exynos7885-jackpotlte-sd.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-sd.dtsi"

INC='#include "exynos7885-jackpotlte-sd.dtsi"'
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"

# USB-C: S2MU004 MUIC (D+/D- switch + OTG boost) and the PD/CC block that
# drives the dwc3 role switch
cp "$M/src/s2mu004-typec.c" "$K/drivers/usb/typec/s2mu004-typec.c"

KCONFIG="$K/drivers/usb/typec/Kconfig"
grep -q 'TYPEC_S2MU004' "$KCONFIG" || sed -i '/^config TYPEC_STUSB160X/i\
config TYPEC_S2MU004\
\ttristate "Samsung S2MU004 Type-C MUIC and CC controller driver"\
\tdepends on I2C\
\tdepends on USB_ROLE_SWITCH || !USB_ROLE_SWITCH\
\thelp\
\t  Say Y here if the USB-C port of the Samsung S2MU004 is to follow\
\t  the CC controller: it sets the USB role switch dwc3 is bound to and\
\t  turns the OTG boost on for a device on the port.\
\n' "$KCONFIG"

MAKEFILE="$K/drivers/usb/typec/Makefile"
grep -q 'TYPEC_S2MU004' "$MAKEFILE" || printf '%s\n' \
	'obj-$(CONFIG_TYPEC_S2MU004)	+= s2mu004-typec.o' >> "$MAKEFILE"

INC='#include "exynos7885-jackpotlte-wifibt.dtsi"'
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"

# Cameras: the rear S5K2P6 and front S5K3P8SP raw drivers plus their board
# nodes. The CSIS receivers and the SoC-side camera clocks, I2C buses and
# CIS_CLK pins come from mainline/patches/0047+0048.
cp "$M/src/s5k2p6.c" "$K/drivers/media/i2c/s5k2p6.c"
cp "$M/src/s5k3p8sp.c" "$K/drivers/media/i2c/s5k3p8sp.c"
cp "$M/dts/exynos7885-jackpotlte-camera.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-camera.dtsi"

CAMKCONFIG="$K/drivers/media/i2c/Kconfig"
grep -q 'VIDEO_S5K2P6' "$CAMKCONFIG" || sed -i '/^config VIDEO_S5K6A3/i\
config VIDEO_S5K2P6\
\ttristate "Samsung S5K2P6 sensor support"\
\tselect V4L2_CCI_I2C\
\thelp\
\t  This is a V4L2 sensor driver for the Samsung S5K2P6 16MP raw\
\t  camera sensor, the rear camera of the Galaxy A8 (2018).\
\n' "$CAMKCONFIG"

grep -q 'VIDEO_S5K3P8SP' "$CAMKCONFIG" || sed -i '/^config VIDEO_S5K6A3/i\
config VIDEO_S5K3P8SP\
\ttristate "Samsung S5K3P8SP sensor support"\
\tselect V4L2_CCI_I2C\
\thelp\
\t  This is a V4L2 sensor driver for the Samsung S5K3P8SP 16MP raw\
\t  camera sensor, the front camera of the Galaxy A8 (2018).\
\n' "$CAMKCONFIG"

CAMMAKE="$K/drivers/media/i2c/Makefile"
grep -q 'CONFIG_VIDEO_S5K2P6' "$CAMMAKE" || sed -i '/CONFIG_VIDEO_S5K6A3/a obj-$(CONFIG_VIDEO_S5K2P6)\t+= s5k2p6.o' "$CAMMAKE"
grep -q 'CONFIG_VIDEO_S5K3P8SP' "$CAMMAKE" || sed -i '/CONFIG_VIDEO_S5K6A3/a obj-$(CONFIG_VIDEO_S5K3P8SP)\t+= s5k3p8sp.o' "$CAMMAKE"

INC='#include "exynos7885-jackpotlte-camera.dtsi"'
grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"

# Audio: ABOX (Samsung DSP) + TFA9872 (TFA2 family) speaker amplifier + the
# COD3035X codec. The TFA2 driver bypasses the CoolFlux DSP: no firmware.
cp "$M/src/tfa98xx.c" "$K/sound/soc/codecs/tfa98xx.c"
CKCONFIG="$K/sound/soc/codecs/Kconfig"
grep -q 'SND_SOC_TFA98XX' "$CKCONFIG" || sed -i '/^config SND_SOC_TLV320ADC3XXX/i\
config SND_SOC_TFA98XX\
\ttristate "NXP/Goodix TFA98xx (TFA2) smart amplifiers"\
\tdepends on I2C\
\tselect REGMAP_I2C\
\thelp\
\t  Enable support for NXP (now Goodix) TFA98xx (TFA2 family) speaker\
\t  amplifiers, e.g. TFA9872. The built-in CoolFlux DSP is bypassed, so no\
\t  vendor container firmware is needed and there is no volume control.\
\n' "$CKCONFIG"
CMAKEFILE="$K/sound/soc/codecs/Makefile"
grep -q 'SND_SOC_TFA98XX' "$CMAKEFILE" || sed -i '/^snd-soc-tfa989x-y := tfa989x.o/a\
snd-soc-tfa98xx-y := tfa98xx.o\
obj-$(CONFIG_SND_SOC_TFA98XX)\t+= snd-soc-tfa98xx.o' "$CMAKEFILE"

cp "$M/src/jackpotlte-sound.c" "$K/sound/soc/samsung/jackpotlte-sound.c"
SKCONFIG="$K/sound/soc/samsung/Kconfig"
grep -q 'SND_SOC_SAMSUNG_JACKPOTLTE' "$SKCONFIG" || sed -i '/^endif #SND_SOC_SAMSUNG/i\
config SND_SOC_SAMSUNG_JACKPOTLTE\
\ttristate "Sound card of the Samsung Galaxy A8 (2018) SM-A530F"\
\tdepends on SND_SOC_SAMSUNG_ABOX && I2C\
\tselect SND_SOC_TFA98XX\
\tselect SND_SOC_COD3035X\
\thelp\
\t  ABOX playback to the TFA9872 speaker amplifier and capture through the\
\t  COD3035X codec (microphones, headphones) of the SM-A530F.\
\n' "$SKCONFIG"
SMAKEFILE="$K/sound/soc/samsung/Makefile"
grep -q 'SND_SOC_SAMSUNG_JACKPOTLTE' "$SMAKEFILE" || printf '%s\n' \
	'snd-soc-jackpotlte-y := jackpotlte-sound.o' \
	'obj-$(CONFIG_SND_SOC_SAMSUNG_JACKPOTLTE) += snd-soc-jackpotlte.o' >> "$SMAKEFILE"

cp "$M/dts/exynos7885-jackpotlte-audio.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-audio.dtsi"
AINC='#include "exynos7885-jackpotlte-audio.dtsi"'
grep -qF "$AINC" "$DTS" || printf '\n%s\n' "$AINC" >> "$DTS"

# Notification LED: RGB block of the S2MU004 IF-PMIC. The MUIC driver
# (s2mu004-typec.c above) registers it as an MFD cell and it borrows that
# driver's regmap.
cp "$M/src/leds-s2mu004-rgb.c" "$K/drivers/leds/rgb/leds-s2mu004-rgb.c"
LEDKCONFIG="$K/drivers/leds/rgb/Kconfig"
grep -q 'LEDS_S2MU004_RGB' "$LEDKCONFIG" || sed -i '/^endif # LEDS_CLASS_MULTICOLOR/i\
config LEDS_S2MU004_RGB\
\ttristate "Samsung S2MU004 RGB notification LED"\
\tdepends on LEDS_CLASS_MULTICOLOR\
\thelp\
\t  RGB notification LED block of the Samsung S2MU004 IF-PMIC, as on\
\t  the Galaxy A8 (2018).\
\n' "$LEDKCONFIG"
LEDMAKE="$K/drivers/leds/rgb/Makefile"
grep -q 'LEDS_S2MU004_RGB' "$LEDMAKE" || printf '%s\n' \
	'obj-$(CONFIG_LEDS_S2MU004_RGB)	+= leds-s2mu004-rgb.o' >> "$LEDMAKE"

# Haptics: LRA haptic block of the S2MU004, exposed as input force-feedback.
cp "$M/src/s2mu004-haptic.c" "$K/drivers/input/misc/s2mu004-haptic.c"
HAPKCONFIG="$K/drivers/input/misc/Kconfig"
grep -q 'INPUT_S2MU004_HAPTIC' "$HAPKCONFIG" || sed -i '$i\
config INPUT_S2MU004_HAPTIC\
\ttristate "Samsung S2MU004 haptic motor"\
\tdepends on I2C\
\tselect INPUT_FF_MEMLESS\
\thelp\
\t  Haptic motor (LRA) block of the Samsung S2MU004 IF-PMIC, exposed as\
\t  an input device with FF_RUMBLE. Found in the Galaxy A8 (2018).\
' "$HAPKCONFIG"
HAPMAKE="$K/drivers/input/misc/Makefile"
grep -q 'INPUT_S2MU004_HAPTIC' "$HAPMAKE" || printf '%s\n' \
	'obj-$(CONFIG_INPUT_S2MU004_HAPTIC)	+= s2mu004-haptic.o' >> "$HAPMAKE"

# Board sensor, LED and haptic nodes
for f in sensors leds haptics; do
	cp "$M/dts/exynos7885-jackpotlte-$f.dtsi" \
		"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-$f.dtsi"
	INC="#include \"exynos7885-jackpotlte-$f.dtsi\""
	grep -qF "$INC" "$DTS" || printf '\n%s\n' "$INC" >> "$DTS"
done

# Charging status and battery info.  The S2MU004 charger/MUIC block (0x3d) had
# no driver, so the gauge's status flipped with the current while charging
# finished; a small charger driver reads VBUS/charge-done from its status
# registers, and the fuel-gauge driver is extended with the battery's health
# and label properties and asks that charger for the charge phase.
cp "$M/src/s2mu004-charger.c" "$K/drivers/power/supply/s2mu004-charger.c"
CHGKCONFIG="$K/drivers/power/supply/Kconfig"
grep -q 'CHARGER_S2MU004' "$CHGKCONFIG" || sed -i '/^config BATTERY_S2MU005/i\
config CHARGER_S2MU004\
\ttristate "Samsung S2MU004 charger"\
\tdepends on I2C && POWER_SUPPLY\
\thelp\
\t  Charger block of the Samsung S2MU004 IF-PMIC, as on the Galaxy A8\
\t  (2018).  It reports VBUS presence and the charge state from the\
\t  charger status registers.\
\n' "$CHGKCONFIG"
CHGMAKE="$K/drivers/power/supply/Makefile"
grep -q 'CHARGER_S2MU004' "$CHGMAKE" || printf '%s\n' \
	'obj-$(CONFIG_CHARGER_S2MU004)	+= s2mu004-charger.o' >> "$CHGMAKE"
cp "$M/src/s2mu005-battery.c" "$K/drivers/power/supply/s2mu005-battery.c"

# Thermistors: the AP (ADC ch0) and Wi-Fi (ADC ch6) NTCs report through a
# small hwmon driver that interpolates the vendor adc/temp tables from the DT.
cp "$M/src/sec-thermistor.c" "$K/drivers/hwmon/sec-thermistor.c"
HWKCONFIG="$K/drivers/hwmon/Kconfig"
grep -q 'SENSORS_SEC_THERMISTOR' "$HWKCONFIG" || sed -i '/^config SENSORS_NTC_THERMISTOR/i\
config SENSORS_SEC_THERMISTOR\
\ttristate "Samsung thermistors with DT ADC/temperature tables"\
\tdepends on IIO\
\thelp\
\t  Thermistors described by ADC value/temperature lookup tables in\
\t  the device tree and read through an IIO ADC channel, as on Samsung\
\t  phones.\
\n' "$HWKCONFIG"
HWMAKE="$K/drivers/hwmon/Makefile"
grep -q 'SENSORS_SEC_THERMISTOR' "$HWMAKE" || sed -i '/SENSORS_NTC_THERMISTOR/a obj-$(CONFIG_SENSORS_SEC_THERMISTOR)\t+= sec-thermistor.o' "$HWMAKE"

# Grip sensor: Abov A96T3X6 on i2c_5, one EV_REL/REL_MISC input device. The
# chip runs its own firmware; the vendor update blob is not needed to use it.
cp "$M/src/a96t3x6.c" "$K/drivers/input/misc/a96t3x6.c"
GRIPKCONFIG="$K/drivers/input/misc/Kconfig"
grep -q 'INPUT_A96T3X6' "$GRIPKCONFIG" || sed -i '$i\
config INPUT_A96T3X6\
\ttristate "Abov A96T3X6 grip sensor"\
\tdepends on I2C\
\tselect REGMAP_I2C\
\thelp\
\t  Say Y here to enable the Abov A96T3X6 capacitive grip (SAR)\
\t  sensor found on the sides of the Samsung Galaxy A8 (2018). It\
\t  reports grip and release as EV_REL/REL_MISC 1 and 2.\
' "$GRIPKCONFIG"
GRIPMAKE="$K/drivers/input/misc/Makefile"
grep -q 'INPUT_A96T3X6' "$GRIPMAKE" || printf '%s\n' \
	'obj-$(CONFIG_INPUT_A96T3X6)	+= a96t3x6.o' >> "$GRIPMAKE"

# Second front camera: the 8 MP SK Hynix SR846 on HSI2C3/CSIS2.  The SoC-level
# HSI2C3, CSIS2 and the CIS_CLK2 pin function are added by the board DT
# (patches 0047/0048/0051 only carry HSI2C0-2 and CSIS0/1).
cp "$M/src/sr846.c" "$K/drivers/media/i2c/sr846.c"
cp "$M/dts/exynos7885-jackpotlte-sr846.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-sr846.dtsi"

grep -q 'VIDEO_SR846' "$CAMKCONFIG" || sed -i '/^config VIDEO_S5K6A3/i\
config VIDEO_SR846\
\ttristate "SK Hynix SR846 sensor support"\
\tselect V4L2_CCI_I2C\
\thelp\
\t  This is a V4L2 sensor driver for the SK Hynix SR846 8MP raw\
\t  camera sensor, the second front camera of the Galaxy A8 (2018).\
\n' "$CAMKCONFIG"

grep -q 'CONFIG_VIDEO_SR846' "$CAMMAKE" || sed -i '/CONFIG_VIDEO_S5K6A3/a obj-$(CONFIG_VIDEO_SR846)\t+= sr846.o' "$CAMMAKE"

SR846INC='#include "exynos7885-jackpotlte-sr846.dtsi"'
grep -qF "$SR846INC" "$DTS" || printf '\n%s\n' "$SR846INC" >> "$DTS"

# NFC: NXP PN553 (nxp-nci) on HSI2C2
cp "$M/dts/exynos7885-jackpotlte-nfc.dtsi" \
	"$K/arch/arm64/boot/dts/exynos/exynos7885-jackpotlte-nfc.dtsi"
NFCINC='#include "exynos7885-jackpotlte-nfc.dtsi"'
grep -qF "$NFCINC" "$DTS" || printf '\n%s\n' "$NFCINC" >> "$DTS"
