// SPDX-License-Identifier: GPL-2.0
/*
 * SK Hynix SR846 8 MP raw image sensor
 *
 * The second (8 MP) front camera of the Galaxy A8 (2018), on HSI2C3 and the
 * CSIS2 receiver: 4 lanes, RAW10, MIPI in VC/DT mode.  The register settings
 * come from the Samsung kernel of the A8 (2018), set file B
 * (fimc-is-cis-sr846-setB.h); the sensor is byte-for-byte register
 * compatible with the vendor CIS driver, including the two large register
 * regions (0x5000 and 0x2000) that the vendor writes as one I2C burst each.
 *
 * PLL: 26 MHz in, pre_pll_clk_div 2, pll_multiplier 0x53 -> 1079 MHz VOC,
 * vt_sys_clk_div 5, vt_pix_clk_div 3, x4 -> 287.7 MHz pixel clock,
 * 3800 pixel clocks per line, 2523 lines per frame -> 30 fps for both modes.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#define SR846_MCLK_FREQ			(26 * HZ_PER_MHZ)
#define SR846_LINK_FREQ			372000000ULL	/* ~744 Mbit/s, DDR */
#define SR846_PIXEL_RATE		287730000ULL
#define SR846_DATA_LANES		4

#define SR846_REG_CHIP_ID		CCI_REG8(0x0002)
#define SR846_REG_SENSOR_ID		CCI_REG8(0x0f14)
#define SR846_REG_MODEL_ID		CCI_REG16(0x0f16)

#define SR846_REG_GROUP_HOLD		CCI_REG8(0x0046)

#define SR846_REG_MODE_SELECT		CCI_REG16(0x0a20)
#define SR846_MODE_STREAMING		0x0100
#define SR846_REG_STREAM_OFF		CCI_REG16(0x0f10)
#define SR846_STREAM_OFF		0x0a00

/* coarse integration time in lines */
#define SR846_REG_EXPOSURE		CCI_REG16(0x0074)
#define SR846_EXPOSURE_MIN		0x06
#define SR846_EXPOSURE_MARGIN		0x06

/* analogue gain code: gain = 1 + val / 16, 0 = 1x, 0xf0 = 16x */
#define SR846_REG_AGAIN			CCI_REG8(0x0077)
#define SR846_AGAIN_MIN			0x00
#define SR846_AGAIN_MAX			0xf0
#define SR846_AGAIN_DEFAULT		0x00

#define SR846_REG_VTS			CCI_REG16(0x0006)
#define SR846_REG_HTS			CCI_REG16(0x0008)
#define SR846_VTS_MAX			0xffff
#define SR846_HTS			3800

#define SR846_NATIVE_WIDTH		3264
#define SR846_NATIVE_HEIGHT		2448

#define to_sr846(_sd)			container_of(_sd, struct sr846, sd)

static const s64 sr846_link_freq_menu[] = {
	SR846_LINK_FREQ,
};

/* The sensor outputs GB/RG in its first row pair */
static const u32 sr846_mbus_formats[] = {
	MEDIA_BUS_FMT_SGBRG10_1X10,	MEDIA_BUS_FMT_SBGGR10_1X10,
	MEDIA_BUS_FMT_SRGGB10_1X10,	MEDIA_BUS_FMT_SGRBG10_1X10,
};

static const char * const sr846_supply_names[] = {
	"vdd",		/* FCAM2 "all LDOs", gpp0-1 */
};

#define SR846_NUM_SUPPLIES	ARRAY_SIZE(sr846_supply_names)

/* Register tables from the A8 (2018) kernel, set file B
 * (fimc-is-cis-sr846-setB.h).  The two large regions are written as one
 * I2C burst each, as the vendor helper does. */
static const u16 sr846_block_5000[276] = {
	0x120b, 0x120a, 0x1209, 0x1208, 0x1207, 0x1206, 0x1205, 0x1204,
	0x93c2, 0x00c1, 0x24f3, 0x425e, 0x00c2, 0xc35e, 0x425f, 0x82a0,
	0xdf4e, 0x4ec2, 0x00c2, 0x934f, 0x24df, 0x4217, 0x7316, 0x4218,
	0x7318, 0x403e, 0x0aa0, 0xb3e2, 0x00c2, 0x24cb, 0x9382, 0x731c,
	0x2003, 0x93ce, 0x0000, 0x23fa, 0x4e6f, 0xf21f, 0x731c, 0x23fc,
	0x42d2, 0x0aa0, 0x0a80, 0x421a, 0x7300, 0x421b, 0x7302, 0x421e,
	0x832a, 0x430f, 0x421c, 0x82ce, 0x421d, 0x82d0, 0x8e0c, 0x7f0d,
	0x4c0e, 0x4d0f, 0x4a0c, 0x4b0d, 0x8e0c, 0x7f0d, 0x2ca6, 0x4a09,
	0x9339, 0x3471, 0x4306, 0x5039, 0xfffd, 0x43a2, 0x7316, 0x4382,
	0x7318, 0x4214, 0x7544, 0x4215, 0x7546, 0x4292, 0x8318, 0x7544,
	0x4292, 0x831a, 0x7546, 0x4a0e, 0x4b0f, 0x821e, 0x832c, 0x721f,
	0x832e, 0x2c08, 0x4382, 0x7540, 0x4382, 0x7542, 0x4216, 0x82ce,
	0x8216, 0x832c, 0x12b0, 0xfe78, 0x0b00, 0x7304, 0x03af, 0x4392,
	0x731c, 0x4482, 0x7544, 0x4582, 0x7546, 0x490a, 0x4a0b, 0x5b0b,
	0x7b0b, 0xe33b, 0x421e, 0x8320, 0x421f, 0x8322, 0x5a0e, 0x6b0f,
	0x4e82, 0x8320, 0x4f82, 0x8322, 0x5226, 0x460c, 0x4c0d, 0x5d0d,
	0x7d0d, 0xe33d, 0x8226, 0x8c0e, 0x7d0f, 0x2c04, 0x4c82, 0x8320,
	0x4d82, 0x8322, 0x4292, 0x8320, 0x7540, 0x4292, 0x8322, 0x7542,
	0x5a07, 0x6b08, 0x421c, 0x831c, 0x430d, 0x470e, 0x480f, 0x8c0e,
	0x7d0f, 0x2c02, 0x4c07, 0x4d08, 0x4782, 0x7316, 0x4882, 0x7318,
	0x460f, 0x890f, 0x421e, 0x7324, 0x8f0e, 0x922e, 0x3401, 0x422e,
	0x4e82, 0x7324, 0x9316, 0x3804, 0x4682, 0x7334, 0x0f00, 0x7300,
	0xd3d2, 0x00c2, 0x3c4d, 0x9329, 0x3422, 0x490e, 0x4e0f, 0x5f0f,
	0x7f0f, 0xe33f, 0x5e82, 0x7316, 0x6f82, 0x7318, 0x521e, 0x8320,
	0x621f, 0x8322, 0x4e82, 0x7540, 0x4f82, 0x7542, 0x421e, 0x7300,
	0x421f, 0x7302, 0x803e, 0x0003, 0x730f, 0x2ff8, 0x12b0, 0xfe78,
	0x0b00, 0x7300, 0x0002, 0x0b00, 0x7304, 0x01f4, 0x3fd9, 0x0b00,
	0x7304, 0x03af, 0x4392, 0x731c, 0x4292, 0x8320, 0x7540, 0x4292,
	0x8322, 0x7542, 0x12b0, 0xfe78, 0x3fcb, 0x4a09, 0x8219, 0x82ce,
	0x3f57, 0x4e6f, 0xf21f, 0x731c, 0x23fc, 0x9382, 0x731c, 0x2003,
	0x93ce, 0x0000, 0x23fa, 0x3f34, 0x9382, 0x730c, 0x23b9, 0x42d2,
	0x0aa0, 0x0a80, 0x9382, 0x730c, 0x27fa, 0x3fb2, 0x0900, 0x732c,
	0x425f, 0x0788, 0x4292, 0x7544, 0x8318, 0x4292, 0x7546, 0x831a,
	0x42d2, 0x0aa0, 0x0a80, 0x4134, 0x4135, 0x4136, 0x4137, 0x4138,
	0x4139, 0x413a, 0x413b, 0x4130,
};

static const u16 sr846_block_2000[352] = {
	0x98eb, 0x00ff, 0x0007, 0x3fff, 0x3fff, 0xc216, 0x1292, 0xc01a,
	0x403d, 0x000e, 0x403e, 0x0b80, 0x403f, 0x82ae, 0x1292, 0xc00c,
	0x4130, 0x43e2, 0x0180, 0x4130, 0x7400, 0x5000, 0x0253, 0x0253,
	0x0851, 0x00d1, 0x0009, 0x5020, 0x000b, 0x0002, 0x0044, 0x0016,
	0x1792, 0x7002, 0x154f, 0x00d5, 0x000b, 0x0019, 0x1698, 0x000e,
	0x099a, 0x0058, 0x7000, 0x1799, 0x0310, 0x03c3, 0x004c, 0x064a,
	0x0001, 0x0007, 0x0bc7, 0x0055, 0x7000, 0x1550, 0x158a, 0x0004,
	0x1488, 0x7010, 0x1508, 0x0004, 0x0016, 0x03d5, 0x0055, 0x08ca,
	0x2019, 0x0007, 0x7057, 0x0fc7, 0x5041, 0x12c8, 0x5060, 0x5080,
	0x2084, 0x12c8, 0x7800, 0x0802, 0x040f, 0x1007, 0x0803, 0x080b,
	0x3803, 0x0807, 0x0404, 0x0400, 0xffff, 0x1292, 0xc006, 0x421f,
	0x0710, 0x523f, 0x4f82, 0x831c, 0x93c2, 0x829f, 0x241e, 0x403d,
	0xfffe, 0x40b2, 0xec78, 0x8324, 0x40b2, 0xec78, 0x8326, 0x40b2,
	0xec78, 0x8328, 0x425f, 0x008c, 0x934f, 0x240e, 0x4d0e, 0x503e,
	0xffd8, 0x4e82, 0x8324, 0xf36f, 0x2407, 0x4e0f, 0x5d0f, 0x4f82,
	0x8326, 0x5d0f, 0x4f82, 0x8328, 0x4130, 0x432d, 0x3fe2, 0x120b,
	0x120a, 0x1209, 0x1208, 0x1207, 0x4292, 0x7540, 0x832c, 0x4292,
	0x7542, 0x832e, 0x93c2, 0x00c1, 0x2405, 0x42d2, 0x8330, 0x82a0,
	0x4392, 0x82d4, 0x1292, 0xc046, 0x4292, 0x7324, 0x832a, 0x93c2,
	0x00c1, 0x244e, 0x4218, 0x7316, 0x4219, 0x7318, 0x421f, 0x0710,
	0x4f0e, 0x430f, 0x480a, 0x490b, 0x8e0a, 0x7f0b, 0x4a0e, 0x4b0f,
	0x803e, 0x0102, 0x730f, 0x283a, 0x403f, 0x0101, 0x832f, 0x43d2,
	0x01b3, 0x4f82, 0x7324, 0x4292, 0x7540, 0x8320, 0x4292, 0x7542,
	0x8322, 0x4347, 0x823f, 0x4f0c, 0x430d, 0x421e, 0x8320, 0x421f,
	0x8322, 0x5e0c, 0x6f0d, 0x8a0c, 0x7b0d, 0x2801, 0x4357, 0x47c2,
	0x8330, 0x93c2, 0x829a, 0x201c, 0x93c2, 0x82a0, 0x2404, 0x43b2,
	0x7540, 0x43b2, 0x7542, 0x93c2, 0x8330, 0x2412, 0x532e, 0x630f,
	0x4e82, 0x8320, 0x4f82, 0x8322, 0x480c, 0x490d, 0x8e0c, 0x7f0d,
	0x2c07, 0x4882, 0x8320, 0x4982, 0x8322, 0x3c02, 0x4a0f, 0x3fc6,
	0x4137, 0x4138, 0x4139, 0x413a, 0x413b, 0x4130, 0x421f, 0x7100,
	0x4f0e, 0x503e, 0xffd8, 0x4e82, 0x7a04, 0x421e, 0x8324, 0x5f0e,
	0x4e82, 0x7a06, 0x0b00, 0x7304, 0x0050, 0x40b2, 0xd081, 0x0b88,
	0x421e, 0x8326, 0x5f0e, 0x4e82, 0x7a0e, 0x521f, 0x8328, 0x4f82,
	0x7a10, 0x0b00, 0x7304, 0x007a, 0x40b2, 0x0081, 0x0b88, 0x4392,
	0x7a0a, 0x0800, 0x7a0c, 0x0b00, 0x7304, 0x022b, 0x40b2, 0xd081,
	0x0b88, 0x0b00, 0x7304, 0x0255, 0x40b2, 0x0081, 0x0b88, 0x9382,
	0x7112, 0x2402, 0x4392, 0x760e, 0x93d2, 0x01b2, 0x2003, 0x42d2,
	0x0aa0, 0x0a80, 0x4130, 0xf0b2, 0xffbf, 0x2004, 0x9382, 0xc314,
	0x2406, 0x12b0, 0xc90a, 0x40b2, 0xc6ce, 0x8246, 0x3c02, 0x12b0,
	0xcab0, 0x42a2, 0x7324, 0x4130, 0x403e, 0x00c2, 0x421f, 0x7314,
	0xf07f, 0x000c, 0x5f4f, 0x5f4f, 0xdfce, 0x0000, 0xf0fe, 0x000f,
	0x0000, 0x4130, 0x40b2, 0x3fff, 0x0a8a, 0x4292, 0x826e, 0x0a9c,
	0x43c2, 0x8330, 0x1292, 0xc018, 0x93c2, 0x0aa0, 0x27fd, 0x4292,
	0x0a9c, 0x826e, 0x4292, 0x0a8a, 0x2008, 0x43d2, 0x0a80, 0x4130,
};

static const struct cci_reg_sequence sr846_global_tail[] = {
	{ CCI_REG16(0x23fe), 0xc056 }, { CCI_REG16(0x3230), 0xfe94 }, { CCI_REG16(0x3232), 0xfc0c },
	{ CCI_REG16(0x3236), 0xfc22 }, { CCI_REG16(0x323a), 0xfddc }, { CCI_REG16(0x323c), 0xfcaa },
	{ CCI_REG16(0x323e), 0xfcfe }, { CCI_REG16(0x3246), 0xe000 }, { CCI_REG16(0x3248), 0xcdb0 },
	{ CCI_REG16(0x324e), 0xfe56 }, { CCI_REG16(0x326a), 0x8302 }, { CCI_REG16(0x326c), 0x830a },
	{ CCI_REG16(0x326e), 0x0000 }, { CCI_REG16(0x32ca), 0xfc28 }, { CCI_REG16(0x32cc), 0xc3bc },
	{ CCI_REG16(0x32ce), 0xc34c }, { CCI_REG16(0x32d0), 0xc35a }, { CCI_REG16(0x32d2), 0xc368 },
	{ CCI_REG16(0x32d4), 0xc376 }, { CCI_REG16(0x32d6), 0xc3c2 }, { CCI_REG16(0x32d8), 0xc3e6 },
	{ CCI_REG16(0x32da), 0x0003 }, { CCI_REG16(0x32dc), 0x0003 }, { CCI_REG16(0x32de), 0x00c7 },
	{ CCI_REG16(0x32e0), 0x0031 }, { CCI_REG16(0x32e2), 0x0031 }, { CCI_REG16(0x32e4), 0x0031 },
	{ CCI_REG16(0x32e6), 0xfc28 }, { CCI_REG16(0x32e8), 0xc3bc }, { CCI_REG16(0x32ea), 0xc384 },
	{ CCI_REG16(0x32ec), 0xc392 }, { CCI_REG16(0x32ee), 0xc3a0 }, { CCI_REG16(0x32f0), 0xc3ae },
	{ CCI_REG16(0x32f2), 0xc3c4 }, { CCI_REG16(0x32f4), 0xc3e6 }, { CCI_REG16(0x32f6), 0x0003 },
	{ CCI_REG16(0x32f8), 0x0003 }, { CCI_REG16(0x32fa), 0x00c7 }, { CCI_REG16(0x32fc), 0x0031 },
	{ CCI_REG16(0x32fe), 0x0031 }, { CCI_REG16(0x3300), 0x0031 }, { CCI_REG16(0x3302), 0x82ca },
	{ CCI_REG16(0x3304), 0xc164 }, { CCI_REG16(0x3306), 0x82e6 }, { CCI_REG16(0x3308), 0xc19c },
	{ CCI_REG16(0x330a), 0x001f }, { CCI_REG16(0x330c), 0x001a }, { CCI_REG16(0x330e), 0x0034 },
	{ CCI_REG16(0x3310), 0x0000 }, { CCI_REG16(0x3312), 0x0000 }, { CCI_REG16(0x3314), 0xfc96 },
	{ CCI_REG16(0x3316), 0xc3d8 }, { CCI_REG16(0x0a20), 0x0000 }, { CCI_REG16(0x0e04), 0x0012 },
	{ CCI_REG16(0x002e), 0x1111 }, { CCI_REG16(0x0032), 0x1111 }, { CCI_REG16(0x0022), 0x0008 },
	{ CCI_REG16(0x0026), 0x0040 }, { CCI_REG16(0x0028), 0x0017 }, { CCI_REG16(0x002c), 0x09cf },
	{ CCI_REG16(0x005c), 0x2101 }, { CCI_REG16(0x0006), 0x09bc }, { CCI_REG16(0x0008), 0x0ed8 },
	{ CCI_REG16(0x000e), 0x0100 }, { CCI_REG16(0x000c), 0x0022 }, { CCI_REG16(0x0a22), 0x0000 },
	{ CCI_REG16(0x0a24), 0x0000 }, { CCI_REG16(0x0804), 0x0000 }, { CCI_REG16(0x0a12), 0x0cc0 },
	{ CCI_REG16(0x0a14), 0x0990 }, { CCI_REG16(0x0074), 0x09b6 }, { CCI_REG16(0x0076), 0x0000 },
	{ CCI_REG16(0x051e), 0x0000 }, { CCI_REG16(0x0200), 0x0400 }, { CCI_REG16(0x0a1a), 0x0c00 },
	{ CCI_REG16(0x0a0c), 0x0010 }, { CCI_REG16(0x0a1e), 0x0ccf }, { CCI_REG16(0x0402), 0x0110 },
	{ CCI_REG16(0x0404), 0x00f4 }, { CCI_REG16(0x0408), 0x0000 }, { CCI_REG16(0x0410), 0x008d },
	{ CCI_REG16(0x0412), 0x011a }, { CCI_REG16(0x0414), 0x864c }, { CCI_REG16(0x021c), 0x0001 },
	{ CCI_REG16(0x0c00), 0x9150 }, { CCI_REG16(0x0c06), 0x0021 }, { CCI_REG16(0x0c10), 0x0040 },
	{ CCI_REG16(0x0c12), 0x0040 }, { CCI_REG16(0x0c14), 0x0040 }, { CCI_REG16(0x0c16), 0x0040 },
	{ CCI_REG16(0x0a02), 0x0000 }, { CCI_REG16(0x0a04), 0x014a }, { CCI_REG16(0x0418), 0x0000 },
	{ CCI_REG16(0x0128), 0x0025 }, { CCI_REG16(0x012a), 0xffff }, { CCI_REG16(0x0120), 0x0041 },
	{ CCI_REG16(0x0122), 0x0371 }, { CCI_REG16(0x012c), 0x001e }, { CCI_REG16(0x012e), 0xffff },
	{ CCI_REG16(0x0124), 0x003b }, { CCI_REG16(0x0126), 0x0373 }, { CCI_REG16(0x0746), 0x0050 },
	{ CCI_REG16(0x0748), 0x01d5 }, { CCI_REG16(0x074a), 0x022b }, { CCI_REG16(0x074c), 0x03b0 },
	{ CCI_REG16(0x0756), 0x043f }, { CCI_REG16(0x0758), 0x3f1d }, { CCI_REG16(0x0b02), 0xe04d },
	{ CCI_REG16(0x0b10), 0x6821 }, { CCI_REG16(0x0b12), 0x0030 }, { CCI_REG16(0x0b14), 0x0001 },
	{ CCI_REG16(0x0a0a), 0x38fd }, { CCI_REG16(0x0a1c), 0x0000 }, { CCI_REG16(0x0900), 0x0300 },
	{ CCI_REG16(0x0902), 0xc319 }, { CCI_REG16(0x0914), 0xc109 }, { CCI_REG16(0x0916), 0x061a },
	{ CCI_REG16(0x0918), 0x0407 }, { CCI_REG16(0x091a), 0x0a0b }, { CCI_REG16(0x091c), 0x0e08 },
	{ CCI_REG16(0x091e), 0x0a00 }, { CCI_REG16(0x090c), 0x03fa }, { CCI_REG16(0x090e), 0x0030 },
	{ CCI_REG16(0x0954), 0x0089 }, { CCI_REG16(0x0956), 0x0000 }, { CCI_REG16(0x0958), 0xc980 },
	{ CCI_REG16(0x095a), 0x6180 }, { CCI_REG16(0x0710), 0x09b0 }, { CCI_REG16(0x0040), 0x0200 },
	{ CCI_REG16(0x0042), 0x0100 }, { CCI_REG16(0x0d04), 0x0000 }, { CCI_REG16(0x0f08), 0x2f04 },
	{ CCI_REG16(0x0f30), 0x001f }, { CCI_REG16(0x0f36), 0x001f }, { CCI_REG16(0x0f04), 0x3a00 },
	{ CCI_REG16(0x0f32), 0x0253 }, { CCI_REG16(0x0f38), 0x059d }, { CCI_REG16(0x0f2a), 0x4124 },
	{ CCI_REG16(0x006a), 0x0100 }, { CCI_REG16(0x004c), 0x0100 },
};

static const struct cci_reg_sequence sr846_3264x2448_30fps[] = {
	{ CCI_REG16(0x002e), 0x1111 }, { CCI_REG16(0x0032), 0x1111 }, { CCI_REG16(0x0022), 0x0008 },
	{ CCI_REG16(0x0026), 0x0040 }, { CCI_REG16(0x0028), 0x0017 }, { CCI_REG16(0x002c), 0x09cf },
	{ CCI_REG16(0x005c), 0x2101 }, { CCI_REG16(0x0006), 0x09db }, { CCI_REG16(0x0008), 0x0ed8 },
	{ CCI_REG16(0x000e), 0x0100 }, { CCI_REG16(0x000c), 0x0022 }, { CCI_REG16(0x0a22), 0x0000 },
	{ CCI_REG16(0x0a24), 0x0000 }, { CCI_REG16(0x0804), 0x0000 }, { CCI_REG16(0x0a12), 0x0cc0 },
	{ CCI_REG16(0x0a14), 0x0990 }, { CCI_REG16(0x0074), 0x09d5 }, { CCI_REG16(0x0076), 0x0000 },
	{ CCI_REG16(0x0a0c), 0x0010 }, { CCI_REG16(0x0a1e), 0x0ccf }, { CCI_REG16(0x0a04), 0x014a },
	{ CCI_REG16(0x0418), 0x0000 }, { CCI_REG16(0x0128), 0x0025 }, { CCI_REG16(0x012a), 0xffff },
	{ CCI_REG16(0x0120), 0x0041 }, { CCI_REG16(0x0122), 0x0371 }, { CCI_REG16(0x012c), 0x001e },
	{ CCI_REG16(0x012e), 0xffff }, { CCI_REG16(0x0124), 0x003b }, { CCI_REG16(0x0126), 0x0373 },
	{ CCI_REG16(0x0b02), 0xe04d }, { CCI_REG16(0x0b10), 0x6821 }, { CCI_REG16(0x0b12), 0x0030 },
	{ CCI_REG16(0x0b14), 0x0001 }, { CCI_REG16(0x0a0a), 0x38fd }, { CCI_REG16(0x0a1c), 0x0000 },
	{ CCI_REG16(0x0710), 0x09b0 }, { CCI_REG16(0x0900), 0x0300 }, { CCI_REG16(0x0902), 0xc319 },
	{ CCI_REG16(0x0914), 0xc109 }, { CCI_REG16(0x0916), 0x061a }, { CCI_REG16(0x0918), 0x0407 },
	{ CCI_REG16(0x091a), 0x0a0b }, { CCI_REG16(0x091c), 0x0e08 }, { CCI_REG16(0x091e), 0x0a00 },
	{ CCI_REG16(0x090c), 0x03fa }, { CCI_REG16(0x090e), 0x0030 }, { CCI_REG16(0x0f08), 0x2f04 },
	{ CCI_REG16(0x0f30), 0x001f }, { CCI_REG16(0x0f36), 0x001f }, { CCI_REG16(0x0f04), 0x3a00 },
	{ CCI_REG16(0x0f32), 0x0253 }, { CCI_REG16(0x0f38), 0x059d }, { CCI_REG16(0x0f2a), 0x4124 },
	{ CCI_REG16(0x004c), 0x0100 },
};

static const struct cci_reg_sequence sr846_1632x1224_30fps[] = {
	{ CCI_REG16(0x002e), 0x3311 }, { CCI_REG16(0x0032), 0x3311 }, { CCI_REG16(0x0022), 0x0008 },
	{ CCI_REG16(0x0026), 0x0040 }, { CCI_REG16(0x0028), 0x0017 }, { CCI_REG16(0x002c), 0x09cf },
	{ CCI_REG16(0x005c), 0x4202 }, { CCI_REG16(0x0006), 0x09db }, { CCI_REG16(0x0008), 0x0ed8 },
	{ CCI_REG16(0x000e), 0x0100 }, { CCI_REG16(0x000c), 0x0122 }, { CCI_REG16(0x0a22), 0x0100 },
	{ CCI_REG16(0x0a24), 0x0000 }, { CCI_REG16(0x0804), 0x0000 }, { CCI_REG16(0x0a12), 0x0660 },
	{ CCI_REG16(0x0a14), 0x04c8 }, { CCI_REG16(0x0074), 0x09d5 }, { CCI_REG16(0x0076), 0x0000 },
	{ CCI_REG16(0x0a0c), 0x0010 }, { CCI_REG16(0x0a1e), 0x0ccf }, { CCI_REG16(0x0a04), 0x016a },
	{ CCI_REG16(0x0418), 0x0000 }, { CCI_REG16(0x0128), 0x0025 }, { CCI_REG16(0x012a), 0xffff },
	{ CCI_REG16(0x0120), 0x0041 }, { CCI_REG16(0x0122), 0x0371 }, { CCI_REG16(0x012c), 0x001e },
	{ CCI_REG16(0x012e), 0xffff }, { CCI_REG16(0x0124), 0x003b }, { CCI_REG16(0x0126), 0x0373 },
	{ CCI_REG16(0x0b02), 0xe04d }, { CCI_REG16(0x0b10), 0x6c21 }, { CCI_REG16(0x0b12), 0x0030 },
	{ CCI_REG16(0x0b14), 0x0005 }, { CCI_REG16(0x0a0a), 0x38fd }, { CCI_REG16(0x0a1c), 0x0000 },
	{ CCI_REG16(0x0710), 0x04e0 }, { CCI_REG16(0x0900), 0x0300 }, { CCI_REG16(0x0902), 0xc319 },
	{ CCI_REG16(0x0914), 0xc105 }, { CCI_REG16(0x0916), 0x030c }, { CCI_REG16(0x0918), 0x0304 },
	{ CCI_REG16(0x091a), 0x0708 }, { CCI_REG16(0x091c), 0x0b04 }, { CCI_REG16(0x091e), 0x0600 },
	{ CCI_REG16(0x090c), 0x01ec }, { CCI_REG16(0x090e), 0x000b }, { CCI_REG16(0x0f08), 0x2f04 },
	{ CCI_REG16(0x0f30), 0x001f }, { CCI_REG16(0x0f36), 0x001f }, { CCI_REG16(0x0f04), 0x3a00 },
	{ CCI_REG16(0x0f32), 0x0253 }, { CCI_REG16(0x0f38), 0x059d }, { CCI_REG16(0x0f2a), 0x4924 },
	{ CCI_REG16(0x004c), 0x0100 },
};

struct sr846_mode {
	u32 width;
	u32 height;
	u32 vts;		/* default frame length */
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

static const struct sr846_mode sr846_supported_modes[] = {
	{
		.width = 3264,
		.height = 2448,
		.vts = 2523,
		.regs = sr846_3264x2448_30fps,
		.num_regs = ARRAY_SIZE(sr846_3264x2448_30fps),
	},
	{
		.width = 1632,
		.height = 1224,
		.vts = 2523,
		.regs = sr846_1632x1224_30fps,
		.num_regs = ARRAY_SIZE(sr846_1632x1224_30fps),
	},
};

struct sr846 {
	struct device *dev;
	struct i2c_client *client;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[SR846_NUM_SUPPLIES];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;

	const struct sr846_mode *mode;
};

/*
 * The vendor writes the large register regions with one i2c message: the
 * base address followed by the values, the sensor auto-incrementing its
 * address.  regmap's cci helpers cannot express that, so do it by hand.
 */
static int sr846_write_block(struct sr846 *sr846, u16 addr, const u16 *vals,
			     unsigned int num)
{
	unsigned int len = 2 + num * 2;
	struct i2c_msg msg;
	u8 *buf;
	unsigned int i;
	int ret;

	buf = kmalloc(len, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	buf[0] = addr >> 8;
	buf[1] = addr & 0xff;
	for (i = 0; i < num; i++) {
		buf[2 + i * 2] = vals[i] >> 8;
		buf[2 + i * 2 + 1] = vals[i] & 0xff;
	}

	msg.addr = sr846->client->addr;
	msg.flags = 0;
	msg.len = len;
	msg.buf = buf;

	ret = i2c_transfer(sr846->client->adapter, &msg, 1);
	kfree(buf);
	if (ret < 0)
		return ret;

	return ret == 1 ? 0 : -EIO;
}

static int sr846_write_global(struct sr846 *sr846)
{
	int ret = 0;

	/* the global table waits 3 ms before the first write */
	usleep_range(3000, 3000);

	cci_write(sr846->regmap, CCI_REG16(0x0e16), 0x0100, &ret);
	if (ret)
		return ret;

	ret = sr846_write_block(sr846, 0x5000, sr846_block_5000,
				ARRAY_SIZE(sr846_block_5000));
	if (ret)
		return ret;

	ret = sr846_write_block(sr846, 0x2000, sr846_block_2000,
				ARRAY_SIZE(sr846_block_2000));
	if (ret)
		return ret;

	cci_multi_reg_write(sr846->regmap, sr846_global_tail,
			    ARRAY_SIZE(sr846_global_tail), &ret);

	return ret;
}

static int sr846_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct sr846 *sr846 = container_of(ctrl->handler, struct sr846,
					   ctrl_handler);
	const struct sr846_mode *mode = sr846->mode;
	s64 exposure_max;
	int ret;

	switch (ctrl->id) {
	case V4L2_CID_VBLANK:
		exposure_max = mode->height + ctrl->val - SR846_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sr846->exposure,
					 sr846->exposure->minimum,
					 exposure_max,
					 sr846->exposure->step,
					 sr846->exposure->default_value);
		break;
	}

	if (!pm_runtime_get_if_active(sr846->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(sr846->regmap, SR846_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sr846->regmap, SR846_REG_EXPOSURE, ctrl->val,
				NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sr846->regmap, SR846_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(sr846->dev);

	return ret;
}

static const struct v4l2_ctrl_ops sr846_ctrl_ops = {
	.s_ctrl = sr846_set_ctrl,
};

static int sr846_init_controls(struct sr846 *sr846)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &sr846->ctrl_handler;
	const struct sr846_mode *mode = sr846->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(ctrl_hdlr, 8);

	sr846->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &sr846_ctrl_ops,
						 V4L2_CID_LINK_FREQ,
						 ARRAY_SIZE(sr846_link_freq_menu) - 1,
						 0, sr846_link_freq_menu);
	/* Set per mode; keep __v4l2_ctrl_handler_setup() out of s_ctrl(). */
	if (sr846->link_freq)
		sr846->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sr846->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &sr846_ctrl_ops,
					      V4L2_CID_PIXEL_RATE,
					      SR846_PIXEL_RATE, SR846_PIXEL_RATE,
					      1, SR846_PIXEL_RATE);

	hblank = SR846_HTS - mode->width;
	sr846->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &sr846_ctrl_ops,
					  V4L2_CID_HBLANK, hblank, hblank, 1,
					  hblank);
	if (sr846->hblank)
		sr846->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = 0;
	sr846->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &sr846_ctrl_ops,
					  V4L2_CID_VBLANK, 0,
					  SR846_VTS_MAX - mode->height, 1,
					  vblank);

	v4l2_ctrl_new_std(ctrl_hdlr, &sr846_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  SR846_AGAIN_MIN, SR846_AGAIN_MAX, 1,
			  SR846_AGAIN_DEFAULT);

	exposure_max = mode->vts - SR846_EXPOSURE_MARGIN;
	sr846->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &sr846_ctrl_ops,
					    V4L2_CID_EXPOSURE,
					    SR846_EXPOSURE_MIN, exposure_max, 1,
					    exposure_max);

	ret = v4l2_fwnode_device_parse(sr846->dev, &props);
	if (ret)
		goto error_free_hdlr;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &sr846_ctrl_ops,
					      &props);
	if (ret)
		goto error_free_hdlr;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_free_hdlr;
	}

	sr846->sd.ctrl_handler = ctrl_hdlr;

	return 0;

error_free_hdlr:
	v4l2_ctrl_handler_free(ctrl_hdlr);

	return ret;
}

static int sr846_enable_streams(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state, u32 pad,
				u64 streams_mask)
{
	struct sr846 *sr846 = to_sr846(sd);
	int ret;

	ret = pm_runtime_resume_and_get(sr846->dev);
	if (ret)
		return ret;

	ret = sr846_write_global(sr846);
	if (ret)
		goto error;

	ret = cci_multi_reg_write(sr846->regmap, sr846->mode->regs,
				  sr846->mode->num_regs, &ret);
	if (ret)
		goto error;

	ret = __v4l2_ctrl_handler_setup(sr846->sd.ctrl_handler);
	if (ret)
		goto error;

	cci_write(sr846->regmap, SR846_REG_MODE_SELECT, SR846_MODE_STREAMING,
		  &ret);
	if (ret)
		goto error;

	return 0;

error:
	dev_err(sr846->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(sr846->dev);

	return ret;
}

static int sr846_disable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct sr846 *sr846 = to_sr846(sd);
	int ret;

	cci_write(sr846->regmap, SR846_REG_STREAM_OFF, SR846_STREAM_OFF, &ret);
	cci_write(sr846->regmap, SR846_REG_MODE_SELECT, 0, &ret);
	if (ret)
		dev_err(sr846->dev, "failed to stop streaming: %d\n", ret);

	pm_runtime_put_autosuspend(sr846->dev);

	return ret;
}

static void sr846_update_pad_format(struct sr846 *sr846,
				    const struct sr846_mode *mode,
				    struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = sr846_mbus_formats[0];
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int sr846_set_pad_format(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_format *fmt)
{
	struct sr846 *sr846 = to_sr846(sd);
	s64 hblank, vblank, exposure_max;
	const struct sr846_mode *mode;

	mode = v4l2_find_nearest_size(sr846_supported_modes,
				      ARRAY_SIZE(sr846_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	sr846_update_pad_format(sr846, mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || sr846->mode == mode)
		goto set_format;

	hblank = SR846_HTS - mode->width;
	__v4l2_ctrl_modify_range(sr846->hblank, hblank, hblank, 1, hblank);

	vblank = 0;
	__v4l2_ctrl_modify_range(sr846->vblank, 0, SR846_VTS_MAX - mode->height,
				 1, vblank);
	__v4l2_ctrl_s_ctrl(sr846->vblank, vblank);

	exposure_max = mode->vts - SR846_EXPOSURE_MARGIN;
	__v4l2_ctrl_modify_range(sr846->exposure, SR846_EXPOSURE_MIN,
				 exposure_max, 1, exposure_max);
	__v4l2_ctrl_s_ctrl(sr846->exposure, exposure_max);

	if (sr846->sd.ctrl_handler->error)
		return sr846->sd.ctrl_handler->error;

	sr846->mode = mode;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int sr846_enum_mbus_code(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *sd_state,
				struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = sr846_mbus_formats[0];

	return 0;
}

static int sr846_enum_frame_size(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *sd_state,
				 struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(sr846_supported_modes))
		return -EINVAL;

	if (fse->code != sr846_mbus_formats[0])
		return -EINVAL;

	fse->min_width = sr846_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = sr846_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int sr846_get_selection(struct v4l2_subdev *sd,
			       struct v4l2_subdev_state *sd_state,
			       struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_NATIVE_SIZE:
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = SR846_NATIVE_WIDTH;
		sel->r.height = SR846_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int sr846_init_state(struct v4l2_subdev *sd,
			    struct v4l2_subdev_state *state)
{
	struct sr846 *sr846 = to_sr846(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = sr846->mode->width,
			.height = sr846->mode->height,
		},
	};

	sr846_set_pad_format(sd, state, &fmt);

	return 0;
}

static const struct v4l2_subdev_video_ops sr846_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops sr846_pad_ops = {
	.set_fmt = sr846_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = sr846_get_selection,
	.enum_mbus_code = sr846_enum_mbus_code,
	.enum_frame_size = sr846_enum_frame_size,
	.enable_streams = sr846_enable_streams,
	.disable_streams = sr846_disable_streams,
};

static const struct v4l2_subdev_ops sr846_subdev_ops = {
	.video = &sr846_video_ops,
	.pad = &sr846_pad_ops,
};

static const struct v4l2_subdev_internal_ops sr846_internal_ops = {
	.init_state = sr846_init_state,
};

static const struct media_entity_operations sr846_subdev_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int sr846_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct sr846 *sr846 = to_sr846(sd);
	int ret;

	ret = regulator_bulk_enable(SR846_NUM_SUPPLIES, sr846->supplies);
	if (ret)
		return ret;

	usleep_range(1000, 2000);

	ret = clk_prepare_enable(sr846->mclk);
	if (ret) {
		regulator_bulk_disable(SR846_NUM_SUPPLIES, sr846->supplies);
		return ret;
	}
	gpiod_set_value_cansleep(sr846->reset_gpio, 0);
	usleep_range(5000, 6000);

	return 0;
}

static int sr846_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct sr846 *sr846 = to_sr846(sd);

	gpiod_set_value_cansleep(sr846->reset_gpio, 1);
	clk_disable_unprepare(sr846->mclk);
	regulator_bulk_disable(SR846_NUM_SUPPLIES, sr846->supplies);

	return 0;
}

static int sr846_identify(struct sr846 *sr846)
{
	u64 rev = 0, sensor_id = 0, model = 0;
	int ret = 0;

	cci_read(sr846->regmap, SR846_REG_CHIP_ID, &rev, &ret);
	cci_read(sr846->regmap, SR846_REG_SENSOR_ID, &sensor_id, &ret);
	cci_read(sr846->regmap, SR846_REG_MODEL_ID, &model, &ret);
	if (ret)
		return dev_err_probe(sr846->dev, ret, "failed to read chip id\n");

	dev_info(sr846->dev, "SR846 revision 0x%02llx id 0x%02llx model 0x%04llx\n",
		 rev, sensor_id, model);

	return 0;
}

static int sr846_check_hwcfg(struct sr846 *sr846)
{
	struct fwnode_handle *fwnode = dev_fwnode(sr846->dev), *ep;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	unsigned long freq_bitmap;
	int ret;

	if (!fwnode)
		return -ENODEV;

	ep = fwnode_graph_get_next_endpoint(fwnode, NULL);
	if (!ep)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(ep, &bus_cfg);
	fwnode_handle_put(ep);
	if (ret)
		return ret;

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != SR846_DATA_LANES) {
		dev_err(sr846->dev, "%u data lanes, needs %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes,
			SR846_DATA_LANES);
		ret = -EINVAL;
		goto endpoint_free;
	}

	ret = v4l2_link_freq_to_bitmap(sr846->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       sr846_link_freq_menu,
				       ARRAY_SIZE(sr846_link_freq_menu),
				       &freq_bitmap);

endpoint_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

static int sr846_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct sr846 *sr846;
	unsigned long freq;
	unsigned int i;
	int ret;

	sr846 = devm_kzalloc(dev, sizeof(*sr846), GFP_KERNEL);
	if (!sr846)
		return -ENOMEM;

	sr846->dev = dev;
	sr846->client = client;
	v4l2_i2c_subdev_init(&sr846->sd, client, &sr846_subdev_ops);

	sr846->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(sr846->regmap))
		return dev_err_probe(dev, PTR_ERR(sr846->regmap),
				     "failed to init CCI\n");

	sr846->mclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(sr846->mclk))
		return dev_err_probe(dev, PTR_ERR(sr846->mclk),
				     "failed to get MCLK\n");

	freq = clk_get_rate(sr846->mclk);
	if (freq != SR846_MCLK_FREQ)
		return dev_err_probe(dev, -EINVAL,
				     "MCLK is %lu Hz, needs 26 MHz\n", freq);

	ret = sr846_check_hwcfg(sr846);
	if (ret)
		return dev_err_probe(dev, ret, "bad endpoint in the DT\n");

	sr846->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(sr846->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(sr846->reset_gpio),
				     "failed to get reset GPIO\n");

	for (i = 0; i < SR846_NUM_SUPPLIES; i++)
		sr846->supplies[i].supply = sr846_supply_names[i];

	ret = devm_regulator_bulk_get(dev, SR846_NUM_SUPPLIES,
				      sr846->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	ret = sr846_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = sr846_identify(sr846);
	if (ret)
		goto power_off;

	sr846->mode = &sr846_supported_modes[0];
	ret = sr846_init_controls(sr846);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init controls\n");
		goto power_off;
	}

	sr846->sd.state_lock = sr846->ctrl_handler.lock;
	sr846->sd.internal_ops = &sr846_internal_ops;
	sr846->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sr846->sd.entity.ops = &sr846_subdev_entity_ops;
	sr846->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	sr846->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&sr846->sd.entity, 1, &sr846->pad);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init media entity pads\n");
		goto v4l2_ctrl_handler_free;
	}

	ret = v4l2_subdev_init_finalize(&sr846->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init the subdev state\n");
		goto media_entity_cleanup;
	}

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev_sensor(&sr846->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to register V4L2 subdev\n");
		goto subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&sr846->sd);
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);

media_entity_cleanup:
	media_entity_cleanup(&sr846->sd.entity);

v4l2_ctrl_handler_free:
	v4l2_ctrl_handler_free(sr846->sd.ctrl_handler);

power_off:
	sr846_power_off(dev);

	return ret;
}

static void sr846_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct sr846 *sr846 = to_sr846(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(sr846->dev);

	if (!pm_runtime_status_suspended(sr846->dev)) {
		sr846_power_off(sr846->dev);
		pm_runtime_set_suspended(sr846->dev);
	}
}

static const struct dev_pm_ops sr846_pm_ops = {
	SET_RUNTIME_PM_OPS(sr846_power_off, sr846_power_on, NULL)
};

static const struct of_device_id sr846_of_match[] = {
	{ .compatible = "samsung,sr846" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, sr846_of_match);

static struct i2c_driver sr846_i2c_driver = {
	.driver = {
		.name = "sr846",
		.pm = &sr846_pm_ops,
		.of_match_table = sr846_of_match,
	},
	.probe = sr846_probe,
	.remove = sr846_remove,
};
module_i2c_driver(sr846_i2c_driver);

MODULE_DESCRIPTION("SK Hynix SR846 image sensor driver");
MODULE_LICENSE("GPL");
