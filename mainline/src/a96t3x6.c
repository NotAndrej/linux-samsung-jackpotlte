// SPDX-License-Identifier: GPL-2.0
/*
 * Abov A96T3X6 grip (SAR) sensor
 *
 * The A96T3X6 is a capacitive proximity sensor used on the sides of the
 * Galaxy A8 (2018) for grip rejection. The chip runs its own firmware from
 * its internal flash and reports a press/release through an interrupt, so
 * no firmware blob is needed here; the vendor update image is only required
 * to reflash a chip whose firmware is older than the vendor's.
 *
 * Events are the vendor ones: EV_REL/REL_MISC 1 on grip, 2 on release.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#define REG_FW_VER		0x01
#define REG_BTNSTATUS		0x07
#define REG_MODEL_NO		0x14
#define REG_SW_RESET		0x1a
#define REG_SAR_ENABLE		0x24
#define REG_SAR_DIFFDATA	0x2a
#define REG_SAR_RAWDATA		0x2e

#define CMD_ON			0x20
#define CMD_OFF			0x10
#define CMD_SW_RESET		0x10

#define A96T3X6_BOOT_DELAY_MS	50
#define A96T3X6_RESET_DELAY_MS	150

struct a96t3x6 {
	struct i2c_client *client;
	struct regmap *regmap;
	struct input_dev *input;
	struct regulator *vdd;
	struct mutex lock;		/* serialises enable/disable with IRQ */
	bool enabled;
};

static const struct regmap_config a96t3x6_regmap_config = {
	.name = "a96t3x6",
	.reg_bits = 8,
	.val_bits = 8,
};

static int a96t3x6_enable(struct a96t3x6 *priv, bool enable)
{
	int ret;

	if (priv->enabled == enable)
		return 0;

	ret = regmap_write(priv->regmap, REG_SAR_ENABLE,
			   enable ? CMD_ON : CMD_OFF);
	if (ret)
		return ret;

	priv->enabled = enable;
	return 0;
}

static irqreturn_t a96t3x6_irq(int irq, void *data)
{
	struct a96t3x6 *priv = data;
	unsigned int status;
	u8 diff[4];
	int ret;

	ret = regmap_read(priv->regmap, REG_BTNSTATUS, &status);
	if (ret)
		return IRQ_HANDLED;

	/* bits 5:4: 0 = no change, 1 = press, 2 = release, 3 = both */
	switch ((status >> 4) & 3) {
	case 1:
	case 3:
		input_report_rel(priv->input, REL_MISC, 1);
		break;
	case 2:
		input_report_rel(priv->input, REL_MISC, 2);
		break;
	default:
		break;
	}
	input_sync(priv->input);

	ret = regmap_bulk_read(priv->regmap, REG_SAR_DIFFDATA, diff,
			       sizeof(diff));
	if (!ret)
		dev_dbg(&priv->client->dev, "diff %u/%u\n",
			(diff[0] << 8) | diff[1], (diff[2] << 8) | diff[3]);

	return IRQ_HANDLED;
}

static int a96t3x6_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct a96t3x6 *priv;
	unsigned int fw, model;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->client = client;
	mutex_init(&priv->lock);
	i2c_set_clientdata(client, priv);

	priv->regmap = devm_regmap_init_i2c(client, &a96t3x6_regmap_config);
	if (IS_ERR(priv->regmap))
		return dev_err_probe(dev, PTR_ERR(priv->regmap),
				     "regmap init failed\n");

	priv->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(priv->vdd))
		return dev_err_probe(dev, PTR_ERR(priv->vdd),
				     "no vdd supply\n");

	ret = regulator_enable(priv->vdd);
	if (ret)
		return dev_err_probe(dev, ret, "cannot power the sensor\n");

	msleep(A96T3X6_BOOT_DELAY_MS);

	ret = regmap_read(priv->regmap, REG_MODEL_NO, &model);
	if (!ret)
		dev_info(dev, "model 0x%02x\n", model);
	ret = regmap_read(priv->regmap, REG_FW_VER, &fw);
	if (!ret)
		dev_info(dev, "firmware 0x%02x\n", fw);

	priv->input = devm_input_allocate_device(dev);
	if (!priv->input) {
		ret = -ENOMEM;
		goto err_vdd;
	}

	priv->input->name = "a96t3x6 grip sensor";
	priv->input->phys = "a96t3x6/input0";
	priv->input->id.bustype = BUS_I2C;
	priv->input->dev.parent = dev;
	input_set_capability(priv->input, EV_REL, REL_MISC);

	ret = input_register_device(priv->input);
	if (ret)
		goto err_vdd;

	mutex_lock(&priv->lock);
	ret = a96t3x6_enable(priv, true);
	mutex_unlock(&priv->lock);
	if (ret)
		goto err_vdd;

	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					a96t3x6_irq, IRQF_ONESHOT,
					client->name, priv);
	if (ret) {
		dev_err_probe(dev, ret, "cannot request IRQ\n");
		goto err_vdd;
	}

	device_init_wakeup(dev, true);
	return 0;

err_vdd:
	regulator_disable(priv->vdd);
	return ret;
}

static void a96t3x6_remove(struct i2c_client *client)
{
	struct a96t3x6 *priv = i2c_get_clientdata(client);

	mutex_lock(&priv->lock);
	a96t3x6_enable(priv, false);
	mutex_unlock(&priv->lock);

	regulator_disable(priv->vdd);
}

static int a96t3x6_suspend(struct device *dev)
{
	struct a96t3x6 *priv = dev_get_drvdata(dev);

	mutex_lock(&priv->lock);
	a96t3x6_enable(priv, false);
	mutex_unlock(&priv->lock);
	disable_irq(priv->client->irq);

	return 0;
}

static int a96t3x6_resume(struct device *dev)
{
	struct a96t3x6 *priv = dev_get_drvdata(dev);
	int ret;

	enable_irq(priv->client->irq);
	mutex_lock(&priv->lock);
	ret = a96t3x6_enable(priv, true);
	mutex_unlock(&priv->lock);

	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(a96t3x6_pm_ops, a96t3x6_suspend,
				a96t3x6_resume);

static const struct i2c_device_id a96t3x6_id[] = {
	{ "a96t3x6", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, a96t3x6_id);

static const struct of_device_id a96t3x6_of_match[] = {
	{ .compatible = "abov,a96t3x6" },
	{ }
};
MODULE_DEVICE_TABLE(of, a96t3x6_of_match);

static struct i2c_driver a96t3x6_driver = {
	.driver = {
		.name = "a96t3x6",
		.pm = pm_sleep_ptr(&a96t3x6_pm_ops),
		.of_match_table = a96t3x6_of_match,
	},
	.probe = a96t3x6_probe,
	.remove = a96t3x6_remove,
	.id_table = a96t3x6_id,
};
module_i2c_driver(a96t3x6_driver);

MODULE_DESCRIPTION("Abov A96T3X6 grip sensor");
MODULE_LICENSE("GPL");