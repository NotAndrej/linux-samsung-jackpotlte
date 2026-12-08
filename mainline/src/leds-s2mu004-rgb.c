// SPDX-License-Identifier: GPL-2.0
/*
 * RGB notification LED of the Samsung S2MU004 IF-PMIC (Galaxy A8 2018). The
 * 4-channel current-sink block shares the charger/MUIC I2C slave (0x3d); three
 * channels are wired R/G/B. Registered as an MFD cell by the MUIC driver and
 * borrows its regmap. Register layout from the downstream leds-s2mu004-rgb.c.
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/led-class-multicolor.h>
#include <dt-bindings/leds/common.h>

#define S2MU004_REG_LED_EN		0x39
#define S2MU004_REG_LED1_CURRENT	0x3a	/* LED1..LED4 at 0x3a..0x3d */
#define S2MU004_LED_NUM			4	/* channels in LED_EN */

/* one 2-bit field per channel in LED_EN */
#define S2MU004_LED_EN_FIELD_MASK	0x3
#define S2MU004_LED_OFF			0x0
#define S2MU004_LED_ON			0x1

/* the board wires the first three channels as R, G, B (col == channel) */
#define S2MU004_LED_RED			0
#define S2MU004_LED_GREEN		1
#define S2MU004_LED_BLUE		2

#define S2MU004_RGB_MAX_BRIGHTNESS	255

struct s2mu004_rgb {
	struct device *dev;
	struct regmap *regmap;
	struct led_classdev_mc mc;
	struct mc_subled subled_info[3];
};

/* a zero per-colour component disables that channel */
static int s2mu004_rgb_apply(struct s2mu004_rgb *rgb,
			     enum led_brightness brightness)
{
	struct led_classdev_mc *mc = &rgb->mc;
	unsigned int en = 0;
	int i, ret;

	led_mc_calc_color_components(mc, brightness);

	for (i = 0; i < mc->num_colors; i++) {
		unsigned int comp = mc->subled_info[i].brightness;
		unsigned int shift = (S2MU004_LED_NUM - i - 1) * 2;

		ret = regmap_write(rgb->regmap,
				   S2MU004_REG_LED1_CURRENT + i, comp);
		if (ret)
			return ret;

		if (comp)
			en |= S2MU004_LED_ON << shift;
	}

	return regmap_update_bits(rgb->regmap, S2MU004_REG_LED_EN,
				  GENMASK(7, 2), en);
}

static int s2mu004_rgb_brightness_set(struct led_classdev *cdev,
				      enum led_brightness brightness)
{
	struct led_classdev_mc *mc = lcdev_to_mccdev(cdev);
	struct s2mu004_rgb *rgb = container_of(mc, struct s2mu004_rgb, mc);

	return s2mu004_rgb_apply(rgb, brightness);
}

static int s2mu004_rgb_probe(struct platform_device *pdev)
{
	struct s2mu004_rgb *rgb;
	int ret;

	rgb = devm_kzalloc(&pdev->dev, sizeof(*rgb), GFP_KERNEL);
	if (!rgb)
		return -ENOMEM;

	/* the LED block lives in the MUIC's regmap (same I2C client) */
	rgb->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!rgb->regmap)
		return dev_err_probe(&pdev->dev, -ENODEV,
				     "no parent regmap\n");
	rgb->dev = &pdev->dev;

	rgb->subled_info[S2MU004_LED_RED].color_index = LED_COLOR_ID_RED;
	rgb->subled_info[S2MU004_LED_RED].channel = S2MU004_LED_RED;
	rgb->subled_info[S2MU004_LED_GREEN].color_index = LED_COLOR_ID_GREEN;
	rgb->subled_info[S2MU004_LED_GREEN].channel = S2MU004_LED_GREEN;
	rgb->subled_info[S2MU004_LED_BLUE].color_index = LED_COLOR_ID_BLUE;
	rgb->subled_info[S2MU004_LED_BLUE].channel = S2MU004_LED_BLUE;

	rgb->mc.num_colors = ARRAY_SIZE(rgb->subled_info);
	rgb->mc.subled_info = rgb->subled_info;
	rgb->mc.led_cdev.name = "s2mu004:rgb";
	rgb->mc.led_cdev.max_brightness = S2MU004_RGB_MAX_BRIGHTNESS;
	rgb->mc.led_cdev.brightness_set_blocking = s2mu004_rgb_brightness_set;
	rgb->mc.led_cdev.flags = LED_CORE_SUSPENDRESUME;

	ret = devm_led_classdev_multicolor_register(&pdev->dev, &rgb->mc);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "failed to register multicolor LED\n");

	platform_set_drvdata(pdev, rgb);

	/* make sure the boot state is off */
	s2mu004_rgb_apply(rgb, LED_OFF);

	dev_info(&pdev->dev, "registered s2mu004:rgb notification LED\n");

	return 0;
}

static struct platform_driver s2mu004_rgb_driver = {
	.probe = s2mu004_rgb_probe,
	.driver = {
		.name = "s2mu004-rgb",
	},
};
module_platform_driver(s2mu004_rgb_driver);

MODULE_AUTHOR("NotAndrej");
MODULE_DESCRIPTION("Samsung S2MU004 RGB notification LED");
MODULE_LICENSE("GPL");
