// SPDX-License-Identifier: GPL-2.0
/*
 * Haptic motor (LRA) of the Samsung S2MU004 IF-PMIC, as on the Galaxy A8
 * (2018) SM-A530F (later hardware revisions; early revisions use a ZH915 on
 * i2c_6 instead -- see the board DTS).
 *
 * The S2MU004 exposes a haptic block on its own I2C slave (0x3a) with a
 * 0x00..0x19 register window: HAPTIC_MODE at 0x0e carries the enable and the
 * pulse mode, the sine/amplitude coefficients shape the drive and AMPCOEF1
 * (0x16) is the amplitude. The stock kernel drives the actuator with an
 * external PWM on TOP pin gpg0-1 (~205 Hz, 50% duty); the chip can also
 * generate the pulse train internally. This driver uses the external PWM when
 * the DT provides one ("pwms") and otherwise falls back to the chip's internal
 * mode, so it works with or without a mainline PWM controller node.
 *
 * It registers an input device with FF_RUMBLE (input force-feedback), the
 * standard interface: fftest / Plasma / Phosh drive it through evdev.
 *
 * Register meanings are from the downstream drivers/motor/s2mu004_haptic.c and
 * include/linux/s2mu004_haptic.h.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/property.h>
#include <linux/pwm.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define S2MU004_REG_HAPTIC_MODE		0x0e
#define S2MU004_REG_SINECOEF1		0x0f
#define S2MU004_REG_SINECOEF2		0x10
#define S2MU004_REG_SINECOEF3		0x11
#define S2MU004_REG_AMPCOEF1		0x16
#define S2MU004_REG_PERI_TAR1		0x0a
#define S2MU004_REG_PERI_TAR2		0x0b
#define S2MU004_REG_DUTY_TAR1		0x0c
#define S2MU004_REG_DUTY_TAR2		0x0d

#define S2MU004_HAPTIC_EN		BIT(0)
#define S2MU004_HAPTIC_EMODE		BIT(5)	/* external pulse (PWM) */
#define S2MU004_AMPCOEF1_MASK		0x7f	/* amplitude, 0..0x7f */

#define S2MU004_DEFAULT_PERIOD_NS	4878048u	/* ~205 Hz, the LRA */
#define S2MU004_DEFAULT_DUTY_NS		2439024u	/* 50 % */

struct s2mu004_haptic {
	struct i2c_client *client;
	struct input_dev *input;
	struct pwm_device *pwm;
	struct mutex lock;
	struct work_struct play_work;
	u8 mode_off;		/* HAPTIC_MODE with the enable bit clear */
	u16 level;		/* last FF magnitude, 0..0xffff */
	bool running;
};

static int s2mu004_haptic_write(struct s2mu004_haptic *h, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(h->client, reg, val);
}

static int s2mu004_haptic_update(struct s2mu004_haptic *h, u8 reg, u8 mask,
				 u8 val)
{
	int old = i2c_smbus_read_byte_data(h->client, reg);

	if (old < 0)
		return old;

	return s2mu004_haptic_write(h, reg, (old & ~mask) | (val & mask));
}

/* one-time chip setup: coefficients and target period/duty from the vendor */
static int s2mu004_haptic_hw_init(struct s2mu004_haptic *h)
{
	struct device *dev = &h->client->dev;
	u32 period = S2MU004_DEFAULT_PERIOD_NS;
	u32 duty = S2MU004_DEFAULT_DUTY_NS;
	int ret;

	device_property_read_u32(dev, "samsung,period-ns", &period);
	device_property_read_u32(dev, "samsung,duty-ns", &duty);

	h->pwm = devm_pwm_get(dev, NULL);
	if (IS_ERR(h->pwm)) {
		ret = PTR_ERR(h->pwm);
		if (ret != -ENODEV && ret != -ENOENT && ret != -ENODATA)
			return dev_err_probe(dev, ret,
					     "failed to get haptic PWM\n");
		h->pwm = NULL;
	}

	if (h->pwm) {
		struct pwm_state state;

		pwm_init_state(h->pwm, &state);
		state.period = period;
		state.duty_cycle = duty;
		state.enabled = false;
		ret = pwm_apply_might_sleep(h->pwm, &state);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to apply PWM state\n");
		h->mode_off = S2MU004_HAPTIC_EMODE;
	} else {
		/* chip-internal pulse generator */
		h->mode_off = 0;
	}

	ret = s2mu004_haptic_update(h, 0x9b, 0x03, 0x03) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_HAPTIC_MODE, h->mode_off) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_SINECOEF1, 0x7b) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_SINECOEF2, 0xb3) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_SINECOEF3, 0x35) ?:
	      s2mu004_haptic_update(h, S2MU004_REG_AMPCOEF1,
				    S2MU004_AMPCOEF1_MASK, 0x3f) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_PERI_TAR1, 0x00) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_PERI_TAR2, 0x00) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_DUTY_TAR1, 0x00) ?:
	      s2mu004_haptic_write(h, S2MU004_REG_DUTY_TAR2, 0x01);
	if (ret)
		dev_err(dev, "failed to initialise the haptic block: %d\n", ret);

	return ret;
}

static int s2mu004_haptic_start(struct s2mu004_haptic *h)
{
	u8 amp = h->level * S2MU004_AMPCOEF1_MASK / 0xffff;
	int ret;

	/* amplitude first, then enable, then the pulse source */
	ret = s2mu004_haptic_update(h, S2MU004_REG_AMPCOEF1,
				    S2MU004_AMPCOEF1_MASK,
				    amp ?: 1);
	if (ret)
		return ret;

	ret = s2mu004_haptic_write(h, S2MU004_REG_HAPTIC_MODE,
				   h->mode_off | S2MU004_HAPTIC_EN);
	if (ret)
		return ret;

	if (h->pwm) {
		ret = pwm_enable(h->pwm);
		if (ret)
			return ret;
	}

	h->running = true;
	dev_dbg(&h->client->dev, "haptic on, amp=%u\n", amp);

	return 0;
}

static void s2mu004_haptic_stop(struct s2mu004_haptic *h)
{
	if (h->pwm)
		pwm_disable(h->pwm);

	s2mu004_haptic_write(h, S2MU004_REG_HAPTIC_MODE, h->mode_off);
	h->running = false;
}

static void s2mu004_haptic_play_work(struct work_struct *work)
{
	struct s2mu004_haptic *h = container_of(work, struct s2mu004_haptic,
						play_work);

	mutex_lock(&h->lock);
	if (h->level && !h->running)
		s2mu004_haptic_start(h);
	else if (!h->level && h->running)
		s2mu004_haptic_stop(h);
	mutex_unlock(&h->lock);
}

static int s2mu004_haptic_play_effect(struct input_dev *dev, void *data,
				      struct ff_effect *effect)
{
	struct s2mu004_haptic *h = input_get_drvdata(dev);

	h->level = effect->u.rumble.strong_magnitude;
	if (!h->level)
		h->level = effect->u.rumble.weak_magnitude;

	schedule_work(&h->play_work);

	return 0;
}

static void s2mu004_haptic_close(struct input_dev *input)
{
	struct s2mu004_haptic *h = input_get_drvdata(input);

	cancel_work_sync(&h->play_work);
	mutex_lock(&h->lock);
	s2mu004_haptic_stop(h);
	h->level = 0;
	mutex_unlock(&h->lock);
}

static int s2mu004_haptic_probe(struct i2c_client *client)
{
	struct s2mu004_haptic *h;
	int ret;

	h = devm_kzalloc(&client->dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	h->client = client;
	mutex_init(&h->lock);
	INIT_WORK(&h->play_work, s2mu004_haptic_play_work);

	ret = s2mu004_haptic_hw_init(h);
	if (ret)
		return ret;

	h->input = devm_input_allocate_device(&client->dev);
	if (!h->input)
		return -ENOMEM;

	h->input->name = "s2mu004-haptic";
	h->input->id.bustype = BUS_I2C;
	h->input->dev.parent = &client->dev;
	h->input->close = s2mu004_haptic_close;
	input_set_drvdata(h->input, h);

	input_set_capability(h->input, EV_FF, FF_RUMBLE);

	ret = input_ff_create_memless(h->input, NULL,
				      s2mu004_haptic_play_effect);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to create FF device\n");

	ret = input_register_device(h->input);
	if (ret)
		return ret;

	i2c_set_clientdata(client, h);

	dev_info(&client->dev, "S2MU004 haptic registered (%s pulse)\n",
		 h->pwm ? "external PWM" : "internal");

	return 0;
}

static void s2mu004_haptic_remove(struct i2c_client *client)
{
	struct s2mu004_haptic *h = i2c_get_clientdata(client);

	cancel_work_sync(&h->play_work);
	s2mu004_haptic_stop(h);
}

static const struct of_device_id s2mu004_haptic_of_match[] = {
	{ .compatible = "samsung,s2mu004-haptic" },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mu004_haptic_of_match);

static struct i2c_driver s2mu004_haptic_driver = {
	.driver = {
		.name = "s2mu004-haptic",
		.of_match_table = s2mu004_haptic_of_match,
	},
	.probe = s2mu004_haptic_probe,
	.remove = s2mu004_haptic_remove,
};
module_i2c_driver(s2mu004_haptic_driver);

MODULE_AUTHOR("NotAndrej");
MODULE_DESCRIPTION("Samsung S2MU004 haptic motor");
MODULE_LICENSE("GPL");
