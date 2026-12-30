// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K3P8SP 16 MP raw image sensor
 *
 * The front camera of the Galaxy A8 (2018): 4 lanes, RAW10, on CSIS0. The
 * register settings come from the Samsung kernel of the A8 (2018), set file
 * B (fimc-is-cis-3p8sp-setB.h). Both modes run the same PLL: 26 MHz in,
 * 1456 Mbit/s per lane, video timing pixel clock 559.62 MHz. The full size
 * mode has 5120 pixel clocks per line, the 2x2 binned mode 10240.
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

#define S5K3P8SP_MCLK_FREQ		(26 * HZ_PER_MHZ)
#define S5K3P8SP_LINK_FREQ		728000000ULL	/* 1456 Mbit/s, DDR */
#define S5K3P8SP_PIXEL_RATE		559620000ULL
#define S5K3P8SP_DATA_LANES		4

#define S5K3P8SP_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K3P8SP_REG_REVISION		CCI_REG8(0x0002)

#define S5K3P8SP_REG_AGAIN_MIN		CCI_REG16(0x0084)
#define S5K3P8SP_REG_AGAIN_MAX		CCI_REG16(0x0086)

#define S5K3P8SP_REG_MODE_SELECT	CCI_REG16(0x0100)
#define S5K3P8SP_MODE_STREAMING		0x0100

#define S5K3P8SP_REG_ORIENTATION	CCI_REG8(0x0101)
#define S5K3P8SP_HFLIP			BIT(0)
#define S5K3P8SP_VFLIP			BIT(1)

/* coarse integration time in lines */
#define S5K3P8SP_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K3P8SP_EXPOSURE_MIN		0x06
#define S5K3P8SP_EXPOSURE_MARGIN	0x4d
#define S5K3P8SP_EXPOSURE_DEFAULT	0x0200

/* analogue gain code: 32 = 1x */
#define S5K3P8SP_REG_AGAIN		CCI_REG16(0x0204)
#define S5K3P8SP_AGAIN_UNITY		0x20

#define S5K3P8SP_REG_VTS		CCI_REG16(0x0340)
#define S5K3P8SP_VTS_MAX		0xffff

#define S5K3P8SP_NATIVE_WIDTH		4608
#define S5K3P8SP_NATIVE_HEIGHT		3456

#define to_s5k3p8sp(_sd)		container_of(_sd, struct s5k3p8sp, sd)

static const s64 s5k3p8sp_link_freq_menu[] = {
	S5K3P8SP_LINK_FREQ,
};

/* The colour order at no flip is GR/BG; flips shift it */
static const u32 s5k3p8sp_mbus_formats[] = {
	MEDIA_BUS_FMT_SGRBG10_1X10,	MEDIA_BUS_FMT_SRGGB10_1X10,
	MEDIA_BUS_FMT_SBGGR10_1X10,	MEDIA_BUS_FMT_SGBRG10_1X10,
};

static const char * const s5k3p8sp_supply_names[] = {
	"vdda",		/* analog, 2.8 V */
	"vddd",		/* digital core */
	"vddio",	/* I/O, 1.8 V */
};

#define S5K3P8SP_NUM_SUPPLIES	ARRAY_SIZE(s5k3p8sp_supply_names)

/* Written once after power on, after the sensor firmware has started */
static const struct cci_reg_sequence s5k3p8sp_global_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x2f38 },
	{ CCI_REG16(0x6f12), 0x0088 },
	{ CCI_REG16(0x6f12), 0x0d70 },
	{ CCI_REG16(0x3604), 0x0002 },
	{ CCI_REG16(0x3606), 0x0103 },
	{ CCI_REG16(0xf496), 0x0048 },
	{ CCI_REG16(0xf43a), 0x0015 },
	{ CCI_REG16(0xf484), 0x0006 },
	{ CCI_REG16(0xf440), 0x00af },
	{ CCI_REG16(0xf442), 0x44c6 },
	{ CCI_REG16(0xf408), 0xfff7 },
	{ CCI_REG16(0x3664), 0x0019 },
	{ CCI_REG16(0xf494), 0x0010 },
	{ CCI_REG16(0x367a), 0x0100 },
	{ CCI_REG16(0x362a), 0x0104 },
	{ CCI_REG16(0x362e), 0x0404 },
	{ CCI_REG16(0x32b2), 0x0008 },
	{ CCI_REG16(0x3286), 0x0003 },
	{ CCI_REG16(0x328a), 0x0005 },
	{ CCI_REG16(0xf47c), 0x001f },
	{ CCI_REG16(0xf62e), 0x00c5 },
	{ CCI_REG16(0xf630), 0x00cd },
	{ CCI_REG16(0xf632), 0x00dd },
	{ CCI_REG16(0xf634), 0x00e5 },
	{ CCI_REG16(0xf636), 0x00f5 },
	{ CCI_REG16(0xf638), 0x00fd },
	{ CCI_REG16(0xf63a), 0x010d },
	{ CCI_REG16(0xf63c), 0x0115 },
	{ CCI_REG16(0xf63e), 0x0125 },
	{ CCI_REG16(0xf640), 0x012d },
	{ CCI_REG16(0x1006), 0x0004 },
	{ CCI_REG16(0x3070), 0x0000 },
	{ CCI_REG16(0x31c0), 0x00c8 },
	{ CCI_REG16(0x31a4), 0x0102 },
	{ CCI_REG16(0x0100), 0x0000 },
};

/* 4608 x 3456, no bin, 4:3, 30 fps */
static const struct cci_reg_sequence s5k3p8sp_4608x3456_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x0136), 0x1a00 },	/* external clock 26.00 MHz */
	{ CCI_REG16(0x0304), 0x0007 },
	{ CCI_REG16(0x0306), 0x0071 },
	{ CCI_REG16(0x030e), 0x0070 },
	{ CCI_REG16(0x3644), 0x008b },
	{ CCI_REG16(0x0344), 0x0018 },	/* x_addr_start */
	{ CCI_REG16(0x0348), 0x1217 },	/* x_addr_end */
	{ CCI_REG16(0x0346), 0x0018 },	/* y_addr_start */
	{ CCI_REG16(0x034a), 0x0d97 },	/* y_addr_end */
	{ CCI_REG16(0x034c), 0x1200 },	/* 4608 */
	{ CCI_REG16(0x034e), 0x0d80 },	/* 3456 */
	{ CCI_REG16(0x0342), 0x1400 },	/* line length: 5120 pclk */
	{ CCI_REG16(0x0340), 0x0e3b },	/* frame length: 3643 lines */
	{ CCI_REG16(0x0202), 0x0200 },
	{ CCI_REG16(0x0200), 0x0618 },	/* fine integration time */
	{ CCI_REG16(0x0900), 0x0011 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x0408), 0x0000 },
	{ CCI_REG16(0x040a), 0x0000 },
	{ CCI_REG16(0x317a), 0x0130 },
	{ CCI_REG16(0x36c4), 0x0000 },
	{ CCI_REG16(0x36c6), 0x0000 },
	{ CCI_REG16(0x36c8), 0x0000 },
	{ CCI_REG16(0x36ca), 0x0000 },
	{ CCI_REG16(0x36cc), 0x0000 },
	{ CCI_REG16(0x36ce), 0x0000 },
	{ CCI_REG16(0x36d0), 0x0000 },
	{ CCI_REG16(0x36d2), 0x0000 },
	{ CCI_REG16(0x36d4), 0x0000 },
	{ CCI_REG16(0x36d6), 0x0000 },
	{ CCI_REG16(0x36d8), 0x0000 },
	{ CCI_REG16(0x36da), 0x0000 },
	{ CCI_REG16(0x36dc), 0x0000 },
	{ CCI_REG16(0x36de), 0x0000 },
	{ CCI_REG16(0x36e0), 0x0000 },
	{ CCI_REG16(0x36e2), 0x0000 },
	{ CCI_REG16(0x6214), 0x7970 },
};

/* 2304 x 1728, 2x2 bin, 4:3, 30 fps */
static const struct cci_reg_sequence s5k3p8sp_2304x1728_regs[] = {
	{ CCI_REG16(0xfcfc), 0x4000 },
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x0136), 0x1a00 },
	{ CCI_REG16(0x0304), 0x0007 },
	{ CCI_REG16(0x0306), 0x0071 },
	{ CCI_REG16(0x030e), 0x0070 },
	{ CCI_REG16(0x3644), 0x008b },
	{ CCI_REG16(0x0344), 0x0008 },
	{ CCI_REG16(0x0348), 0x1227 },
	{ CCI_REG16(0x0346), 0x0018 },
	{ CCI_REG16(0x034a), 0x0d97 },
	{ CCI_REG16(0x034c), 0x0900 },	/* 2304 */
	{ CCI_REG16(0x034e), 0x06c0 },	/* 1728 */
	{ CCI_REG16(0x0342), 0x2800 },	/* line length: 10240 pclk */
	{ CCI_REG16(0x0340), 0x071e },	/* frame length: 1822 lines */
	{ CCI_REG16(0x0202), 0x0200 },
	{ CCI_REG16(0x0200), 0x0618 },
	{ CCI_REG16(0x0900), 0x0112 },	/* 2x2 binning */
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0003 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0001 },
	{ CCI_REG16(0x0404), 0x0020 },
	{ CCI_REG16(0x0408), 0x0008 },
	{ CCI_REG16(0x040a), 0x0000 },
	{ CCI_REG16(0x317a), 0x0130 },
	{ CCI_REG16(0x36c4), 0xffe6 },
	{ CCI_REG16(0x36c6), 0xffe6 },
	{ CCI_REG16(0x36c8), 0xffe6 },
	{ CCI_REG16(0x36ca), 0xffe6 },
	{ CCI_REG16(0x36cc), 0xffe6 },
	{ CCI_REG16(0x36ce), 0xffe6 },
	{ CCI_REG16(0x36d0), 0xffe6 },
	{ CCI_REG16(0x36d2), 0xffe6 },
	{ CCI_REG16(0x36d4), 0xffe6 },
	{ CCI_REG16(0x36d6), 0xffe6 },
	{ CCI_REG16(0x36d8), 0xffe6 },
	{ CCI_REG16(0x36da), 0xffe6 },
	{ CCI_REG16(0x36dc), 0xffe6 },
	{ CCI_REG16(0x36de), 0xffe6 },
	{ CCI_REG16(0x36e0), 0xffe6 },
	{ CCI_REG16(0x36e2), 0xffe6 },
	{ CCI_REG16(0x6214), 0x7970 },
};

struct s5k3p8sp_reg_list {
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k3p8sp_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;			/* default frame length: 30 fps */
	u32 vts_min;			/* shortest frame length */
	const struct s5k3p8sp_reg_list reg_list;
};

static const struct s5k3p8sp_mode s5k3p8sp_supported_modes[] = {
	{
		.width = 4608,
		.height = 3456,
		.hts = 5120,
		.vts = 3643,
		.vts_min = 3643,
		.reg_list = {
			.regs = s5k3p8sp_4608x3456_regs,
			.num_regs = ARRAY_SIZE(s5k3p8sp_4608x3456_regs),
		},
	},
	{
		.width = 2304,
		.height = 1728,
		.hts = 10240,
		.vts = 1822,
		.vts_min = 1822,
		.reg_list = {
			.regs = s5k3p8sp_2304x1728_regs,
			.num_regs = ARRAY_SIZE(s5k3p8sp_2304x1728_regs),
		},
	},
};

struct s5k3p8sp {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K3P8SP_NUM_SUPPLIES];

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

	const struct s5k3p8sp_mode *mode;
};

static int s5k3p8sp_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k3p8sp *s5k3p8sp = container_of(ctrl->handler, struct s5k3p8sp,
						 ctrl_handler);
	const struct s5k3p8sp_mode *mode = s5k3p8sp->mode;
	s64 exposure_max;
	int ret;

	switch (ctrl->id) {
	case V4L2_CID_HFLIP:
	case V4L2_CID_VFLIP:
		/* The orientation is written when streaming starts */
		return 0;
	case V4L2_CID_VBLANK:
		/* The longest exposure follows the frame length */
		exposure_max = mode->height + ctrl->val - S5K3P8SP_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(s5k3p8sp->exposure,
					 s5k3p8sp->exposure->minimum,
					 exposure_max,
					 s5k3p8sp->exposure->step,
					 s5k3p8sp->exposure->default_value);
		break;
	}

	/* The controls are written when the sensor is powered for streaming */
	if (!pm_runtime_get_if_active(s5k3p8sp->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_AGAIN,
				ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_EXPOSURE,
				ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(s5k3p8sp->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k3p8sp_ctrl_ops = {
	.s_ctrl = s5k3p8sp_set_ctrl,
};

static int s5k3p8sp_init_controls(struct s5k3p8sp *s5k3p8sp)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &s5k3p8sp->ctrl_handler;
	const struct s5k3p8sp_mode *mode = s5k3p8sp->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(ctrl_hdlr, 10);

	s5k3p8sp->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr,
					&s5k3p8sp_ctrl_ops, V4L2_CID_LINK_FREQ,
					ARRAY_SIZE(s5k3p8sp_link_freq_menu) - 1,
					0, s5k3p8sp_link_freq_menu);
	if (s5k3p8sp->link_freq)
		s5k3p8sp->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	s5k3p8sp->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
						 V4L2_CID_PIXEL_RATE,
						 S5K3P8SP_PIXEL_RATE,
						 S5K3P8SP_PIXEL_RATE, 1,
						 S5K3P8SP_PIXEL_RATE);

	hblank = mode->hts - mode->width;
	s5k3p8sp->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					     V4L2_CID_HBLANK, hblank,
					     hblank, 1, hblank);
	if (s5k3p8sp->hblank)
		s5k3p8sp->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	s5k3p8sp->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					     V4L2_CID_VBLANK,
					     mode->vts_min - mode->height,
					     S5K3P8SP_VTS_MAX - mode->height, 1,
					     vblank);

	v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  s5k3p8sp->again_min, s5k3p8sp->again_max, 1,
			  S5K3P8SP_AGAIN_UNITY);

	exposure_max = mode->vts - S5K3P8SP_EXPOSURE_MARGIN;
	s5k3p8sp->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					       V4L2_CID_EXPOSURE,
					       S5K3P8SP_EXPOSURE_MIN,
					       exposure_max, 1,
					       S5K3P8SP_EXPOSURE_DEFAULT);

	s5k3p8sp->hflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					    V4L2_CID_HFLIP, 0, 1, 1, 0);
	if (s5k3p8sp->hflip)
		s5k3p8sp->hflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	s5k3p8sp->vflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					    V4L2_CID_VFLIP, 0, 1, 1, 0);
	if (s5k3p8sp->vflip)
		s5k3p8sp->vflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	ret = v4l2_fwnode_device_parse(s5k3p8sp->dev, &props);
	if (ret)
		goto error_free_hdlr;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &s5k3p8sp_ctrl_ops,
					      &props);
	if (ret)
		goto error_free_hdlr;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_free_hdlr;
	}

	s5k3p8sp->sd.ctrl_handler = ctrl_hdlr;

	return 0;

error_free_hdlr:
	v4l2_ctrl_handler_free(ctrl_hdlr);

	return ret;
}

static int s5k3p8sp_enable_streams(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *state, u32 pad,
				   u64 streams_mask)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);
	const struct s5k3p8sp_reg_list *reg_list = &s5k3p8sp->mode->reg_list;
	int ret;

	ret = pm_runtime_resume_and_get(s5k3p8sp->dev);
	if (ret)
		return ret;

	cci_multi_reg_write(s5k3p8sp->regmap, s5k3p8sp_global_regs,
			    ARRAY_SIZE(s5k3p8sp_global_regs), &ret);
	cci_multi_reg_write(s5k3p8sp->regmap, reg_list->regs,
			    reg_list->num_regs, &ret);
	if (ret)
		goto error;

	ret = __v4l2_ctrl_handler_setup(s5k3p8sp->sd.ctrl_handler);

	cci_write(s5k3p8sp->regmap, CCI_REG16(0x6028), 0x4000, &ret);
	cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_ORIENTATION,
		  (s5k3p8sp->vflip->val ? S5K3P8SP_VFLIP : 0) |
		  (s5k3p8sp->hflip->val ? S5K3P8SP_HFLIP : 0), &ret);
	cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_MODE_SELECT,
		  S5K3P8SP_MODE_STREAMING, &ret);
	if (ret)
		goto error;

	/* No flips while the colour order is in use */
	__v4l2_ctrl_grab(s5k3p8sp->vflip, true);
	__v4l2_ctrl_grab(s5k3p8sp->hflip, true);

	return 0;

error:
	dev_err(s5k3p8sp->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5k3p8sp->dev);

	return ret;
}

static int s5k3p8sp_disable_streams(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *state, u32 pad,
				    u64 streams_mask)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);
	int ret;

	ret = cci_write(s5k3p8sp->regmap, S5K3P8SP_REG_MODE_SELECT, 0, NULL);
	if (ret)
		dev_err(s5k3p8sp->dev, "failed to stop streaming: %d\n", ret);

	__v4l2_ctrl_grab(s5k3p8sp->vflip, false);
	__v4l2_ctrl_grab(s5k3p8sp->hflip, false);

	pm_runtime_put_autosuspend(s5k3p8sp->dev);

	return ret;
}

static u32 s5k3p8sp_get_format_code(struct s5k3p8sp *s5k3p8sp)
{
	unsigned int i;

	i = (s5k3p8sp->vflip->val ? 2 : 0) | (s5k3p8sp->hflip->val ? 1 : 0);

	return s5k3p8sp_mbus_formats[i];
}

static void s5k3p8sp_update_pad_format(struct s5k3p8sp *s5k3p8sp,
				       const struct s5k3p8sp_mode *mode,
				       struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = s5k3p8sp_get_format_code(s5k3p8sp);
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k3p8sp_set_pad_format(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *state,
				   struct v4l2_subdev_format *fmt)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);
	s64 hblank, vblank, exposure_max;
	const struct s5k3p8sp_mode *mode;

	mode = v4l2_find_nearest_size(s5k3p8sp_supported_modes,
				      ARRAY_SIZE(s5k3p8sp_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k3p8sp_update_pad_format(s5k3p8sp, mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || s5k3p8sp->mode == mode)
		goto set_format;

	/* A new mode: new limits, 30 fps and the default exposure */
	hblank = mode->hts - mode->width;
	__v4l2_ctrl_modify_range(s5k3p8sp->hblank, hblank, hblank, 1, hblank);

	vblank = mode->vts - mode->height;
	__v4l2_ctrl_modify_range(s5k3p8sp->vblank, mode->vts_min - mode->height,
				 S5K3P8SP_VTS_MAX - mode->height, 1, vblank);
	__v4l2_ctrl_s_ctrl(s5k3p8sp->vblank, vblank);

	exposure_max = mode->vts - S5K3P8SP_EXPOSURE_MARGIN;
	__v4l2_ctrl_modify_range(s5k3p8sp->exposure, S5K3P8SP_EXPOSURE_MIN,
				 exposure_max, 1, S5K3P8SP_EXPOSURE_DEFAULT);
	__v4l2_ctrl_s_ctrl(s5k3p8sp->exposure, S5K3P8SP_EXPOSURE_DEFAULT);

	if (s5k3p8sp->sd.ctrl_handler->error)
		return s5k3p8sp->sd.ctrl_handler->error;

	s5k3p8sp->mode = mode;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5k3p8sp_enum_mbus_code(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *sd_state,
				   struct v4l2_subdev_mbus_code_enum *code)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);

	if (code->index > 0)
		return -EINVAL;

	code->code = s5k3p8sp_get_format_code(s5k3p8sp);

	return 0;
}

static int s5k3p8sp_enum_frame_size(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *sd_state,
				    struct v4l2_subdev_frame_size_enum *fse)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);

	if (fse->index >= ARRAY_SIZE(s5k3p8sp_supported_modes))
		return -EINVAL;

	if (fse->code != s5k3p8sp_get_format_code(s5k3p8sp))
		return -EINVAL;

	fse->min_width = s5k3p8sp_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k3p8sp_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k3p8sp_get_selection(struct v4l2_subdev *sd,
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
		sel->r.width = S5K3P8SP_NATIVE_WIDTH;
		sel->r.height = S5K3P8SP_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5k3p8sp_init_state(struct v4l2_subdev *sd,
			       struct v4l2_subdev_state *state)
{
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k3p8sp->mode->width,
			.height = s5k3p8sp->mode->height,
		},
	};

	s5k3p8sp_set_pad_format(sd, state, &fmt);

	return 0;
}

static const struct v4l2_subdev_video_ops s5k3p8sp_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k3p8sp_pad_ops = {
	.set_fmt = s5k3p8sp_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5k3p8sp_get_selection,
	.enum_mbus_code = s5k3p8sp_enum_mbus_code,
	.enum_frame_size = s5k3p8sp_enum_frame_size,
	.enable_streams = s5k3p8sp_enable_streams,
	.disable_streams = s5k3p8sp_disable_streams,
};

static const struct v4l2_subdev_ops s5k3p8sp_subdev_ops = {
	.video = &s5k3p8sp_video_ops,
	.pad = &s5k3p8sp_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k3p8sp_internal_ops = {
	.init_state = s5k3p8sp_init_state,
};

static const struct media_entity_operations s5k3p8sp_subdev_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k3p8sp_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);
	int ret;

	ret = regulator_bulk_enable(S5K3P8SP_NUM_SUPPLIES, s5k3p8sp->supplies);
	if (ret)
		return ret;

	usleep_range(1000, 2000);

	ret = clk_prepare_enable(s5k3p8sp->mclk);
	if (ret) {
		regulator_bulk_disable(S5K3P8SP_NUM_SUPPLIES, s5k3p8sp->supplies);
		return ret;
	}
	gpiod_set_value_cansleep(s5k3p8sp->reset_gpio, 0);
	usleep_range(3000, 4000);

	return 0;
}

static int s5k3p8sp_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);

	gpiod_set_value_cansleep(s5k3p8sp->reset_gpio, 1);
	clk_disable_unprepare(s5k3p8sp->mclk);
	regulator_bulk_disable(S5K3P8SP_NUM_SUPPLIES, s5k3p8sp->supplies);

	return 0;
}

static int s5k3p8sp_identify(struct s5k3p8sp *s5k3p8sp)
{
	u64 id, rev, again_min, again_max;
	int ret = 0;

	cci_read(s5k3p8sp->regmap, S5K3P8SP_REG_CHIP_ID, &id, &ret);
	cci_read(s5k3p8sp->regmap, S5K3P8SP_REG_REVISION, &rev, &ret);
	if (ret)
		return dev_err_probe(s5k3p8sp->dev, ret,
				     "failed to read chip id\n");

	/* The S5K3P8SP reports 0x3p8; nothing depends on it yet */
	dev_info(s5k3p8sp->dev,
		 "S5K3P8SP chip id 0x%04llx revision 0x%02llx\n", id, rev);

	/* The gain range the sensor reports about itself */
	cci_read(s5k3p8sp->regmap, S5K3P8SP_REG_AGAIN_MIN, &again_min, &ret);
	cci_read(s5k3p8sp->regmap, S5K3P8SP_REG_AGAIN_MAX, &again_max, &ret);
	if (ret || again_min < S5K3P8SP_AGAIN_UNITY || again_max <= again_min) {
		dev_warn(s5k3p8sp->dev, "no gain range (%d), using 1x-32x\n",
			 ret);
		again_min = S5K3P8SP_AGAIN_UNITY;
		again_max = 32 * S5K3P8SP_AGAIN_UNITY;
	}
	s5k3p8sp->again_min = again_min;
	s5k3p8sp->again_max = again_max;

	return 0;
}

static int s5k3p8sp_check_hwcfg(struct s5k3p8sp *s5k3p8sp)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5k3p8sp->dev), *ep;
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

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != S5K3P8SP_DATA_LANES) {
		dev_err(s5k3p8sp->dev, "%u data lanes, needs %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes,
			S5K3P8SP_DATA_LANES);
		ret = -EINVAL;
		goto endpoint_free;
	}

	ret = v4l2_link_freq_to_bitmap(s5k3p8sp->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5k3p8sp_link_freq_menu,
				       ARRAY_SIZE(s5k3p8sp_link_freq_menu),
				       &freq_bitmap);

endpoint_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

static int s5k3p8sp_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5k3p8sp *s5k3p8sp;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k3p8sp = devm_kzalloc(dev, sizeof(*s5k3p8sp), GFP_KERNEL);
	if (!s5k3p8sp)
		return -ENOMEM;

	s5k3p8sp->dev = dev;
	v4l2_i2c_subdev_init(&s5k3p8sp->sd, client, &s5k3p8sp_subdev_ops);

	s5k3p8sp->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k3p8sp->regmap))
		return dev_err_probe(dev, PTR_ERR(s5k3p8sp->regmap),
				     "failed to init CCI\n");

	s5k3p8sp->mclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(s5k3p8sp->mclk))
		return dev_err_probe(dev, PTR_ERR(s5k3p8sp->mclk),
				     "failed to get MCLK\n");

	freq = clk_get_rate(s5k3p8sp->mclk);
	if (freq != S5K3P8SP_MCLK_FREQ)
		return dev_err_probe(dev, -EINVAL,
				     "MCLK is %lu Hz, needs 26 MHz\n", freq);

	ret = s5k3p8sp_check_hwcfg(s5k3p8sp);
	if (ret)
		return dev_err_probe(dev, ret, "bad endpoint in the DT\n");

	s5k3p8sp->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(s5k3p8sp->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(s5k3p8sp->reset_gpio),
				     "failed to get reset GPIO\n");

	for (i = 0; i < S5K3P8SP_NUM_SUPPLIES; i++)
		s5k3p8sp->supplies[i].supply = s5k3p8sp_supply_names[i];

	ret = devm_regulator_bulk_get(dev, S5K3P8SP_NUM_SUPPLIES,
				      s5k3p8sp->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	ret = s5k3p8sp_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = s5k3p8sp_identify(s5k3p8sp);
	if (ret)
		goto power_off;

	s5k3p8sp->mode = &s5k3p8sp_supported_modes[0];
	ret = s5k3p8sp_init_controls(s5k3p8sp);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init controls\n");
		goto power_off;
	}

	s5k3p8sp->sd.state_lock = s5k3p8sp->ctrl_handler.lock;
	s5k3p8sp->sd.internal_ops = &s5k3p8sp_internal_ops;
	s5k3p8sp->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k3p8sp->sd.entity.ops = &s5k3p8sp_subdev_entity_ops;
	s5k3p8sp->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k3p8sp->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k3p8sp->sd.entity, 1, &s5k3p8sp->pad);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init media entity pads\n");
		goto v4l2_ctrl_handler_free;
	}

	ret = v4l2_subdev_init_finalize(&s5k3p8sp->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init the subdev state\n");
		goto media_entity_cleanup;
	}

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev_sensor(&s5k3p8sp->sd);
	if (ret) {
		dev_err_probe(dev, ret, "failed to register V4L2 subdev\n");
		goto subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&s5k3p8sp->sd);
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);

media_entity_cleanup:
	media_entity_cleanup(&s5k3p8sp->sd.entity);

v4l2_ctrl_handler_free:
	v4l2_ctrl_handler_free(s5k3p8sp->sd.ctrl_handler);

power_off:
	s5k3p8sp_power_off(dev);

	return ret;
}

static void s5k3p8sp_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k3p8sp *s5k3p8sp = to_s5k3p8sp(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5k3p8sp->dev);

	if (!pm_runtime_status_suspended(s5k3p8sp->dev)) {
		s5k3p8sp_power_off(s5k3p8sp->dev);
		pm_runtime_set_suspended(s5k3p8sp->dev);
	}
}

static const struct dev_pm_ops s5k3p8sp_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k3p8sp_power_off, s5k3p8sp_power_on, NULL)
};

static const struct of_device_id s5k3p8sp_of_match[] = {
	{ .compatible = "samsung,s5k3p8sp" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k3p8sp_of_match);

static struct i2c_driver s5k3p8sp_i2c_driver = {
	.driver = {
		.name = "s5k3p8sp",
		.pm = &s5k3p8sp_pm_ops,
		.of_match_table = s5k3p8sp_of_match,
	},
	.probe = s5k3p8sp_probe,
	.remove = s5k3p8sp_remove,
};
module_i2c_driver(s5k3p8sp_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K3P8SP image sensor driver");
MODULE_LICENSE("GPL");