// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K2P6 16 MP raw image sensor
 *
 * The rear camera of the Galaxy A8 (2018): 4 lanes, RAW10, on CSIS1. The
 * register settings come from the Samsung kernel of the A8 (2018), set file
 * B (fimc-is-cis-2p6); the PDAF tail is switched off before stream-on (its
 * second MIPI VC aborts the frame otherwise), so the visible frame is the
 * full 4608x3456 (or the 2x2 binned 2304x1728). Both modes run the same PLL:
 * 26 MHz in, 1443 Mbit/s per lane for the full size, 1352 for the binned
 * one, video timing pixel clock 560.44 MHz, 5160 pixel clocks per line.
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

#define S5K2P6_MCLK_FREQ		(26 * HZ_PER_MHZ)
#define S5K2P6_LINK_FREQ_1443		721500000ULL	/* 1443 Mbit/s, DDR */
#define S5K2P6_LINK_FREQ_1352		676000000ULL	/* 1352 Mbit/s, DDR */
#define S5K2P6_PIXEL_RATE		560440000ULL
#define S5K2P6_DATA_LANES		4

#define S5K2P6_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K2P6_REG_REVISION		CCI_REG8(0x0002)

#define S5K2P6_REG_AGAIN_MIN		CCI_REG16(0x0084)
#define S5K2P6_REG_AGAIN_MAX		CCI_REG16(0x0086)

#define S5K2P6_REG_MODE_SELECT		CCI_REG16(0x0100)
#define S5K2P6_MODE_STREAMING		0x0100

#define S5K2P6_REG_ORIENTATION		CCI_REG8(0x0101)
#define S5K2P6_HFLIP			BIT(0)
#define S5K2P6_VFLIP			BIT(1)

/* coarse integration time in lines */
#define S5K2P6_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K2P6_EXPOSURE_MIN		0x07
#define S5K2P6_EXPOSURE_MARGIN		0x08
#define S5K2P6_EXPOSURE_DEFAULT		0x0e10

/* analogue gain code the sensor reports about itself */
#define S5K2P6_REG_AGAIN		CCI_REG16(0x0204)
#define S5K2P6_AGAIN_DEFAULT		0x80

#define S5K2P6_REG_VTS			CCI_REG16(0x0340)
#define S5K2P6_VTS_MAX			0xffff
#define S5K2P6_HTS			5160

#define S5K2P6_NATIVE_WIDTH		4608
#define S5K2P6_NATIVE_HEIGHT		3456

#define to_s5k2p6(_sd)			container_of(_sd, struct s5k2p6, sd)

static const s64 s5k2p6_link_freq_menu[] = {
	S5K2P6_LINK_FREQ_1443,
	S5K2P6_LINK_FREQ_1352,
};

/* The colour order at no flip is GR/BG; flips shift it */
static const u32 s5k2p6_mbus_formats[] = {
	MEDIA_BUS_FMT_SGRBG10_1X10,	MEDIA_BUS_FMT_SRGGB10_1X10,
	MEDIA_BUS_FMT_SBGGR10_1X10,	MEDIA_BUS_FMT_SGBRG10_1X10,
};

static const char * const s5k2p6_supply_names[] = {
	"vddd",		/* digital core, 1.2 V */
	"vdda",		/* analog, 2.8 V */
	"vddio",	/* I/O, 1.8 V */
};

#define S5K2P6_NUM_SUPPLIES	ARRAY_SIZE(s5k2p6_supply_names)

/* Written once after power on, after the sensor firmware has started */
static const struct cci_reg_sequence s5k2p6_global_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x0100), 0x0000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0xf43a), 0x000c },
	{ CCI_REG16(0xf470), 0x000d },
	{ CCI_REG16(0x602a), 0x1c50 },
	{ CCI_REG16(0x6f12), 0x15ff },
	{ CCI_REG16(0x3092), 0x0000 },
	{ CCI_REG16(0x3088), 0x0101 },
	{ CCI_REG16(0x602a), 0x13ce },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x602a), 0x196c },
	{ CCI_REG16(0x6f12), 0x8010 },
	{ CCI_REG16(0x31d2), 0x0220 },
	{ CCI_REG16(0x602a), 0x195e },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x3816), 0x0140 },
	{ CCI_REG16(0x3818), 0x0140 },
	{ CCI_REG16(0x3854), 0x0008 },
	{ CCI_REG16(0x3856), 0x0008 },
	{ CCI_REG16(0x3858), 0x0008 },
	{ CCI_REG16(0x385a), 0x0008 },
	{ CCI_REG16(0xf440), 0x002f },
	{ CCI_REG16(0x319c), 0x0130 },
	{ CCI_REG16(0x602a), 0x1266 },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x30d4), 0x0001 },
	{ CCI_REG16(0x30d6), 0x002b },
	{ CCI_REG16(0xb138), 0x0000 },
	{ CCI_REG16(0x0344), 0x0018 },
	{ CCI_REG16(0x0348), 0x1217 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0408), 0x0000 },
	{ CCI_REG16(0x040a), 0x0000 },
	{ CCI_REG16(0x0136), 0x1a00 },	/* external clock 26.00 MHz */
	{ CCI_REG16(0x0300), 0x0003 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x030c), 0x0004 },
	{ CCI_REG16(0x300a), 0x0000 },
	{ CCI_REG16(0x0200), 0x0200 },
	{ CCI_REG16(0x0204), 0x0080 },
	{ CCI_REG16(0x37c0), 0x0002 },
	{ CCI_REG16(0x37c2), 0x0103 },
	{ CCI_REG16(0x3004), 0x0003 },
	{ CCI_REG16(0x0114), 0x0300 },	/* 4 lanes */
	{ CCI_REG16(0x304c), 0x0000 },
	{ CCI_REG16(0x3ac4), 0x0100 },
	{ CCI_REG16(0x3e04), 0x0100 },
	{ CCI_REG16(0x3b02), 0x000f },
	{ CCI_REG16(0x3b34), 0x0000 },
	{ CCI_REG16(0x3ad0), 0x0066 },
	{ CCI_REG16(0x3b0c), 0x0000 },
	{ CCI_REG16(0x3b3e), 0x001e },
	{ CCI_REG16(0x3ada), 0x0085 },
	{ CCI_REG16(0x3b16), 0x000f },
	{ CCI_REG16(0x3b48), 0x0046 },
	{ CCI_REG16(0x3ae4), 0x00ad },
	{ CCI_REG16(0x3b20), 0xffe2 },
	{ CCI_REG16(0x3b52), 0x0000 },
	{ CCI_REG16(0x3aee), 0x0085 },
	{ CCI_REG16(0x3e0e), 0x0fef },
	{ CCI_REG16(0x3e18), 0x1010 },
	{ CCI_REG16(0x3e22), 0x1018 },
	{ CCI_REG16(0x6214), 0x7970 },
};

/* 4608 x 3456, no bin, 4:3, 30 fps */
static const struct cci_reg_sequence s5k2p6_4608x3456_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x30ce), 0x0000 },
	{ CCI_REG16(0x37f6), 0x0021 },
	{ CCI_REG16(0x3198), 0x0007 },
	{ CCI_REG16(0x319a), 0x0100 },
	{ CCI_REG16(0x319c), 0x0130 },
	{ CCI_REG16(0x3056), 0x0100 },
	{ CCI_REG16(0x602a), 0x1bb0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x0b0e), 0x0100 },
	{ CCI_REG16(0x30d8), 0x0100 },
	{ CCI_REG16(0x31b0), 0x0008 },
	{ CCI_REG16(0x0340), 0x0e1a },	/* frame length: 3610 lines */
	{ CCI_REG16(0x0342), 0x1428 },	/* line length: 5160 pclk */
	{ CCI_REG16(0x0344), 0x0018 },
	{ CCI_REG16(0x0346), 0x0010 },
	{ CCI_REG16(0x0348), 0x1217 },
	{ CCI_REG16(0x034a), 0x0d8f },
	{ CCI_REG16(0x034c), 0x1200 },	/* 4608 */
	{ CCI_REG16(0x034e), 0x0d80 },	/* 3456 */
	{ CCI_REG16(0x0900), 0x0011 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0000 },
	{ CCI_REG16(0x0306), 0x0061 },
	{ CCI_REG16(0x1130), 0x440e },
	{ CCI_REG16(0x030e), 0x006f },
	{ CCI_REG16(0x300a), 0x0000 },
	{ CCI_REG16(0x0202), 0x0e10 },
	{ CCI_REG16(0x021e), 0x0e10 },
	{ CCI_REG16(0x0216), 0x0000 },
	{ CCI_REG16(0x6214), 0x7970 },
};

/* 2304 x 1728, 2x2 bin, 4:3, 30 fps */
static const struct cci_reg_sequence s5k2p6_2304x1728_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x30ce), 0x0040 },
	{ CCI_REG16(0x37f6), 0x0031 },
	{ CCI_REG16(0x3198), 0x0066 },
	{ CCI_REG16(0x319a), 0x0000 },
	{ CCI_REG16(0x319c), 0x0130 },
	{ CCI_REG16(0x3056), 0x0100 },
	{ CCI_REG16(0x602a), 0x1bb0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x0b0e), 0x0100 },
	{ CCI_REG16(0x30d8), 0x0100 },
	{ CCI_REG16(0x31b0), 0x0004 },
	{ CCI_REG16(0x0340), 0x0e1a },
	{ CCI_REG16(0x0342), 0x1428 },
	{ CCI_REG16(0x0344), 0x0018 },
	{ CCI_REG16(0x0346), 0x0010 },
	{ CCI_REG16(0x0348), 0x1217 },
	{ CCI_REG16(0x034a), 0x0d8f },
	{ CCI_REG16(0x034c), 0x0900 },	/* 2304 */
	{ CCI_REG16(0x034e), 0x06c0 },	/* 1728 */
	{ CCI_REG16(0x0900), 0x0112 },	/* 2x2 binning */
	{ CCI_REG16(0x0386), 0x0003 },
	{ CCI_REG16(0x0400), 0x0001 },
	{ CCI_REG16(0x0404), 0x0020 },
	{ CCI_REG16(0x0306), 0x0061 },
	{ CCI_REG16(0x1130), 0x440e },
	{ CCI_REG16(0x030e), 0x0068 },
	{ CCI_REG16(0x300a), 0x0000 },
	{ CCI_REG16(0x0202), 0x0e10 },
	{ CCI_REG16(0x021e), 0x0e10 },
	{ CCI_REG16(0x0216), 0x0000 },
	{ CCI_REG16(0x6214), 0x7970 },
};

struct s5k2p6_reg_list {
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k2p6_mode {
	u32 width;
	u32 height;
	u32 vts;			/* default frame length: 30 fps */
	u32 vts_min;			/* shortest frame length */
	u8 link_freq_idx;
	const struct s5k2p6_reg_list reg_list;
};

static const struct s5k2p6_mode s5k2p6_supported_modes[] = {
	{
		.width = 4608,
		.height = 3456,
		.vts = 3610,
		.vts_min = 3610,
		.link_freq_idx = 0,
		.reg_list = {
			.regs = s5k2p6_4608x3456_regs,
			.num_regs = ARRAY_SIZE(s5k2p6_4608x3456_regs),
		},
	},
	{
		.width = 2304,
		.height = 1728,
		.vts = 3610,
		.vts_min = 3610,
		.link_freq_idx = 1,
		.reg_list = {
			.regs = s5k2p6_2304x1728_regs,
			.num_regs = ARRAY_SIZE(s5k2p6_2304x1728_regs),
		},
	},
};

struct s5k2p6 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K2P6_NUM_SUPPLIES];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vflip;
	struct v4l2_ctrl *hflip;

	u16 again_min;
	u16 again_max;

	const struct s5k2p6_mode *mode;
};

static int s5k2p6_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k2p6 *s5k2p6 = container_of(ctrl->handler, struct s5k2p6,
					     ctrl_handler);
	const struct s5k2p6_mode *mode = s5k2p6->mode;
	s64 exposure_max;
	int ret;

	switch (ctrl->id) {
	case V4L2_CID_HFLIP:
	case V4L2_CID_VFLIP:
		/* The orientation is written when streaming starts */
		return 0;
	case V4L2_CID_VBLANK:
		/* The longest exposure follows the frame length */
		exposure_max = mode->height + ctrl->val - S5K2P6_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(s5k2p6->exposure,
					 s5k2p6->exposure->minimum,
					 exposure_max,
					 s5k2p6->exposure->step,
					 s5k2p6->exposure->default_value);
		break;
	}

	/* The controls are written when the sensor is powered for streaming */
	if (!pm_runtime_get_if_active(s5k2p6->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5k2p6->regmap, S5K2P6_REG_AGAIN,
				ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5k2p6->regmap, S5K2P6_REG_EXPOSURE,
				ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5k2p6->regmap, S5K2P6_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(s5k2p6->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k2p6_ctrl_ops = {
	.s_ctrl = s5k2p6_set_ctrl,
};

static int s5k2p6_init_controls(struct s5k2p6 *s5k2p6)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &s5k2p6->ctrl_handler;
	const struct s5k2p6_mode *mode = s5k2p6->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(ctrl_hdlr, 10);

	s5k2p6->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr,
					&s5k2p6_ctrl_ops, V4L2_CID_LINK_FREQ,
					ARRAY_SIZE(s5k2p6_link_freq_menu) - 1,
					mode->link_freq_idx,
					s5k2p6_link_freq_menu);
	/* Set per mode; keep __v4l2_ctrl_handler_setup() out of s_ctrl(). */
	if (s5k2p6->link_freq)
		s5k2p6->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	s5k2p6->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       S5K2P6_PIXEL_RATE,
					       S5K2P6_PIXEL_RATE, 1,
					       S5K2P6_PIXEL_RATE);

	hblank = S5K2P6_HTS - mode->width;
	s5k2p6->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					   V4L2_CID_HBLANK, hblank,
					   hblank, 1, hblank);
	if (s5k2p6->hblank)
		s5k2p6->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	s5k2p6->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					   V4L2_CID_VBLANK,
					   mode->vts_min - mode->height,
					   S5K2P6_VTS_MAX - mode->height, 1,
					   vblank);

	v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  s5k2p6->again_min, s5k2p6->again_max, 1,
			  S5K2P6_AGAIN_DEFAULT);

	exposure_max = mode->vts - S5K2P6_EXPOSURE_MARGIN;
	s5k2p6->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5K2P6_EXPOSURE_MIN,
					     exposure_max, 1,
					     S5K2P6_EXPOSURE_DEFAULT);

	s5k2p6->hflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					  V4L2_CID_HFLIP, 0, 1, 1, 0);
	if (s5k2p6->hflip)
		s5k2p6->hflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	s5k2p6->vflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k2p6_ctrl_ops,
					  V4L2_CID_VFLIP, 0, 1, 1, 0);
	if (s5k2p6->vflip)
		s5k2p6->vflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	ret = v4l2_fwnode_device_parse(s5k2p6->dev, &props);
	if (ret)
		goto error_free_hdlr;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &s5k2p6_ctrl_ops,
					      &props);
	if (ret)
		goto error_free_hdlr;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_free_hdlr;
	}

	s5k2p6->sd.ctrl_handler = ctrl_hdlr;

	return 0;

error_free_hdlr:
	v4l2_ctrl_handler_free(ctrl_hdlr);

	return ret;
}

static int s5k2p6_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);
	const struct s5k2p6_reg_list *reg_list = &s5k2p6->mode->reg_list;
	int ret;

	ret = pm_runtime_resume_and_get(s5k2p6->dev);
	if (ret)
		return ret;

	/* The link rate follows the mode; the receiver reads it from here */
	__v4l2_ctrl_s_ctrl(s5k2p6->link_freq, s5k2p6->mode->link_freq_idx);

	/* Release the sensor's internal ISP/ARM core, else it never drives MIPI */
	cci_write(s5k2p6->regmap, CCI_REG16(0xfcfc), 0x4000, &ret);
	cci_write(s5k2p6->regmap, CCI_REG16(0x6010), 0x0001, &ret);
	usleep_range(3000, 3000);

	cci_multi_reg_write(s5k2p6->regmap, s5k2p6_global_regs,
			    ARRAY_SIZE(s5k2p6_global_regs), &ret);
	cci_multi_reg_write(s5k2p6->regmap, reg_list->regs,
			    reg_list->num_regs, &ret);
	if (ret)
		goto error;

	ret = __v4l2_ctrl_handler_setup(s5k2p6->sd.ctrl_handler);

	/* PDAF tail mode off, which the vendor driver always writes pre-stream */
	cci_write(s5k2p6->regmap, CCI_REG16(0x6028), 0x2000, &ret);
	cci_write(s5k2p6->regmap, CCI_REG16(0x602a), 0x1bb0, &ret);
	cci_write(s5k2p6->regmap, CCI_REG16(0x6f12), 0x0100, &ret);

	cci_write(s5k2p6->regmap, CCI_REG16(0x6028), 0x4000, &ret);
	cci_write(s5k2p6->regmap, CCI_REG16(0x0216), 0x0000, &ret);
	cci_write(s5k2p6->regmap, CCI_REG16(0x31fa), 0x0000, &ret);
	cci_write(s5k2p6->regmap, S5K2P6_REG_ORIENTATION,
		  (s5k2p6->vflip->val ? S5K2P6_VFLIP : 0) |
		  (s5k2p6->hflip->val ? S5K2P6_HFLIP : 0), &ret);
	cci_write(s5k2p6->regmap, S5K2P6_REG_MODE_SELECT,
		  S5K2P6_MODE_STREAMING, &ret);
	if (ret)
		goto error;

	/* No flips while the colour order is in use */
	__v4l2_ctrl_grab(s5k2p6->vflip, true);
	__v4l2_ctrl_grab(s5k2p6->hflip, true);

	return 0;

error:
	dev_err(s5k2p6->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5k2p6->dev);

	return ret;
}

static int s5k2p6_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);
	int ret;

	ret = cci_write(s5k2p6->regmap, S5K2P6_REG_MODE_SELECT, 0, NULL);
	if (ret)
		dev_err(s5k2p6->dev, "failed to stop streaming: %d\n", ret);

	__v4l2_ctrl_grab(s5k2p6->vflip, false);
	__v4l2_ctrl_grab(s5k2p6->hflip, false);

	pm_runtime_put_autosuspend(s5k2p6->dev);

	return ret;
}

static u32 s5k2p6_get_format_code(struct s5k2p6 *s5k2p6)
{
	unsigned int i;

	i = (s5k2p6->vflip->val ? 2 : 0) | (s5k2p6->hflip->val ? 1 : 0);

	return s5k2p6_mbus_formats[i];
}

static void s5k2p6_update_pad_format(struct s5k2p6 *s5k2p6,
				     const struct s5k2p6_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = s5k2p6_get_format_code(s5k2p6);
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k2p6_set_pad_format(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_format *fmt)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);
	s64 hblank, vblank, exposure_max;
	const struct s5k2p6_mode *mode;

	mode = v4l2_find_nearest_size(s5k2p6_supported_modes,
				      ARRAY_SIZE(s5k2p6_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k2p6_update_pad_format(s5k2p6, mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || s5k2p6->mode == mode)
		goto set_format;

	/* A new mode: new limits, 30 fps and the default exposure */
	__v4l2_ctrl_s_ctrl(s5k2p6->link_freq, mode->link_freq_idx);

	hblank = S5K2P6_HTS - mode->width;
	__v4l2_ctrl_modify_range(s5k2p6->hblank, hblank, hblank, 1, hblank);

	vblank = mode->vts - mode->height;
	__v4l2_ctrl_modify_range(s5k2p6->vblank, mode->vts_min - mode->height,
				 S5K2P6_VTS_MAX - mode->height, 1, vblank);
	__v4l2_ctrl_s_ctrl(s5k2p6->vblank, vblank);

	exposure_max = mode->vts - S5K2P6_EXPOSURE_MARGIN;
	__v4l2_ctrl_modify_range(s5k2p6->exposure, S5K2P6_EXPOSURE_MIN,
				 exposure_max, 1, S5K2P6_EXPOSURE_DEFAULT);
	__v4l2_ctrl_s_ctrl(s5k2p6->exposure, S5K2P6_EXPOSURE_DEFAULT);

	if (s5k2p6->sd.ctrl_handler->error)
		return s5k2p6->sd.ctrl_handler->error;

	s5k2p6->mode = mode;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5k2p6_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *sd_state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);

	if (code->index > 0)
		return -EINVAL;

	code->code = s5k2p6_get_format_code(s5k2p6);

	return 0;
}

static int s5k2p6_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);

	if (fse->index >= ARRAY_SIZE(s5k2p6_supported_modes))
		return -EINVAL;

	if (fse->code != s5k2p6_get_format_code(s5k2p6))
		return -EINVAL;

	fse->min_width = s5k2p6_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k2p6_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k2p6_get_selection(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *sd_state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = S5K2P6_NATIVE_WIDTH;
		sel->r.height = S5K2P6_NATIVE_HEIGHT;
		return 0;
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = S5K2P6_NATIVE_WIDTH;
		sel->r.height = S5K2P6_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5k2p6_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k2p6->mode->width,
			.height = s5k2p6->mode->height,
		},
	};

	s5k2p6_set_pad_format(sd, state, &fmt);

	return 0;
}

static const struct v4l2_subdev_video_ops s5k2p6_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k2p6_pad_ops = {
	.set_fmt = s5k2p6_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5k2p6_get_selection,
	.enum_mbus_code = s5k2p6_enum_mbus_code,
	.enum_frame_size = s5k2p6_enum_frame_size,
	.enable_streams = s5k2p6_enable_streams,
	.disable_streams = s5k2p6_disable_streams,
};

static const struct v4l2_subdev_ops s5k2p6_subdev_ops = {
	.video = &s5k2p6_video_ops,
	.pad = &s5k2p6_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k2p6_internal_ops = {
	.init_state = s5k2p6_init_state,
};

static const struct media_entity_operations s5k2p6_subdev_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k2p6_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);
	int ret;

	ret = regulator_bulk_enable(S5K2P6_NUM_SUPPLIES, s5k2p6->supplies);
	if (ret)
		return ret;

	/* The 2.8 V analog rail needs ~7 ms to settle before the reset */
	usleep_range(10000, 11000);

	ret = clk_prepare_enable(s5k2p6->mclk);
	if (ret) {
		regulator_bulk_disable(S5K2P6_NUM_SUPPLIES, s5k2p6->supplies);
		return ret;
	}
	gpiod_set_value_cansleep(s5k2p6->reset_gpio, 0);
	usleep_range(3000, 4000);

	return 0;
}

static int s5k2p6_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);

	gpiod_set_value_cansleep(s5k2p6->reset_gpio, 1);
	clk_disable_unprepare(s5k2p6->mclk);
	regulator_bulk_disable(S5K2P6_NUM_SUPPLIES, s5k2p6->supplies);

	return 0;
}

static int s5k2p6_identify(struct s5k2p6 *s5k2p6)
{
	u64 id, rev, again_min, again_max;
	int ret = 0;

	cci_read(s5k2p6->regmap, S5K2P6_REG_CHIP_ID, &id, &ret);
	cci_read(s5k2p6->regmap, S5K2P6_REG_REVISION, &rev, &ret);
	if (ret)
		return dev_err_probe(s5k2p6->dev, ret, "failed to read chip id\n");

	/* The S5K2P6 reports 0x2p6; nothing depends on it yet */
	dev_info(s5k2p6->dev, "S5K2P6 chip id 0x%04llx revision 0x%02llx\n",
		 id, rev);

	/* The gain range the sensor reports about itself */
	cci_read(s5k2p6->regmap, S5K2P6_REG_AGAIN_MIN, &again_min, &ret);
	cci_read(s5k2p6->regmap, S5K2P6_REG_AGAIN_MAX, &again_max, &ret);
	if (ret || !again_min || again_max <= again_min) {
		dev_warn(s5k2p6->dev, "no gain range (%d), using 0x80-0x400\n",
			 ret);
		again_min = S5K2P6_AGAIN_DEFAULT;
		again_max = 0x400;
	}
	s5k2p6->again_min = again_min;
	s5k2p6->again_max = again_max;

	return 0;
}

static int s5k2p6_check_hwcfg(struct s5k2p6 *s5k2p6)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5k2p6->dev), *ep;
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

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != S5K2P6_DATA_LANES) {
		dev_err(s5k2p6->dev, "%u data lanes, needs %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes,
			S5K2P6_DATA_LANES);
		ret = -EINVAL;
		goto endpoint_free;
	}

	ret = v4l2_link_freq_to_bitmap(s5k2p6->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5k2p6_link_freq_menu,
				       ARRAY_SIZE(s5k2p6_link_freq_menu),
				       &freq_bitmap);

endpoint_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

static int s5k2p6_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5k2p6 *s5k2p6;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k2p6 = devm_kzalloc(dev, sizeof(*s5k2p6), GFP_KERNEL);
	if (!s5k2p6)
		return -ENOMEM;

	s5k2p6->dev = dev;
	v4l2_i2c_subdev_init(&s5k2p6->sd, client, &s5k2p6_subdev_ops);

	s5k2p6->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k2p6->regmap))
		return dev_err_probe(dev, PTR_ERR(s5k2p6->regmap),
				     "failed to init CCI\n");

	s5k2p6->mclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(s5k2p6->mclk))
		return dev_err_probe(dev, PTR_ERR(s5k2p6->mclk),
				     "failed to get MCLK\n");

	freq = clk_get_rate(s5k2p6->mclk);
	if (freq != S5K2P6_MCLK_FREQ)
		return dev_err_probe(dev, -EINVAL,
				     "MCLK is %lu Hz, needs 26 MHz\n", freq);

	ret = s5k2p6_check_hwcfg(s5k2p6);
	if (ret)
		return dev_err_probe(dev, ret, "bad endpoint in the DT\n");

	s5k2p6->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(s5k2p6->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(s5k2p6->reset_gpio),
				     "failed to get reset GPIO\n");

	for (i = 0; i < S5K2P6_NUM_SUPPLIES; i++)
		s5k2p6->supplies[i].supply = s5k2p6_supply_names[i];

	ret = devm_regulator_bulk_get(dev, S5K2P6_NUM_SUPPLIES,
				      s5k2p6->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	ret = s5k2p6_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = s5k2p6_identify(s5k2p6);
	if (ret)
		goto power_off;

	s5k2p6->mode = &s5k2p6_supported_modes[0];
	ret = s5k2p6_init_controls(s5k2p6);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init controls\n");
		goto power_off;
	}

	s5k2p6->sd.state_lock = s5k2p6->ctrl_handler.lock;
	s5k2p6->sd.internal_ops = &s5k2p6_internal_ops;
	s5k2p6->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k2p6->sd.entity.ops = &s5k2p6_subdev_entity_ops;
	s5k2p6->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k2p6->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k2p6->sd.entity, 1, &s5k2p6->pad);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init media entity pads\n");
		goto v4l2_ctrl_handler_free;
	}

	ret = v4l2_subdev_init_finalize(&s5k2p6->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init the subdev state\n");
		goto media_entity_cleanup;
	}

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev_sensor(&s5k2p6->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to register V4L2 subdev\n");
		goto subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&s5k2p6->sd);
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);

media_entity_cleanup:
	media_entity_cleanup(&s5k2p6->sd.entity);

v4l2_ctrl_handler_free:
	v4l2_ctrl_handler_free(s5k2p6->sd.ctrl_handler);

power_off:
	s5k2p6_power_off(dev);

	return ret;
}

static void s5k2p6_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k2p6 *s5k2p6 = to_s5k2p6(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5k2p6->dev);

	if (!pm_runtime_status_suspended(s5k2p6->dev)) {
		s5k2p6_power_off(s5k2p6->dev);
		pm_runtime_set_suspended(s5k2p6->dev);
	}
}

static const struct dev_pm_ops s5k2p6_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k2p6_power_off, s5k2p6_power_on, NULL)
};

static const struct of_device_id s5k2p6_of_match[] = {
	{ .compatible = "samsung,s5k2p6" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k2p6_of_match);

static struct i2c_driver s5k2p6_i2c_driver = {
	.driver = {
		.name = "s5k2p6",
		.pm = &s5k2p6_pm_ops,
		.of_match_table = s5k2p6_of_match,
	},
	.probe = s5k2p6_probe,
	.remove = s5k2p6_remove,
};
module_i2c_driver(s5k2p6_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K2P6 image sensor driver");
MODULE_LICENSE("GPL");
