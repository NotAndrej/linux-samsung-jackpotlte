// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung thermistors read through the Exynos ADC
 *
 * The board describes the NTC with the adc/temperature lookup tables the
 * vendor kernel used (same values, tenths of a degree Celsius). The AP and
 * Wi-Fi thermistors of the Galaxy A8 (2018) are channels 0 and 6 of the
 * Exynos 7885 ADC.
 */

#include <linux/hwmon.h>
#include <linux/iio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

#define SEC_THERM_SAMPLES	5

struct sec_therm_chip {
	const char *name;
};

struct sec_therm {
	struct device *dev;
	struct iio_channel *chan;
	const char *name;
	struct {
		s32 adc;
		s32 temp;	/* tenths of a degree Celsius */
	} *table;
	unsigned int table_len;
};

static int sec_therm_read_adc(struct sec_therm *th, int *value)
{
	int raw, lo = 0, hi = 0, sum = 0;
	int i, ret;

	for (i = 0; i < SEC_THERM_SAMPLES; i++) {
		ret = iio_read_channel_raw(th->chan, &raw);
		if (ret < 0)
			return ret;

		if (i == 0) {
			lo = raw;
			hi = raw;
		} else {
			lo = min(lo, raw);
			hi = max(hi, raw);
			sum += raw;
		}
	}

	*value = (sum - lo - hi) / (SEC_THERM_SAMPLES - 2);
	return 0;
}

static int sec_therm_adc_to_temp(struct sec_therm *th, int adc)
{
	unsigned int low = 0, high = th->table_len - 1;
	int temp;

	if (adc <= th->table[low].adc)
		return th->table[low].temp;
	if (adc >= th->table[high].adc)
		return th->table[high].temp;

	while (low + 1 < high) {
		unsigned int mid = (low + high) / 2;

		if (th->table[mid].adc <= adc)
			low = mid;
		else
			high = mid;
	}

	temp = th->table[high].temp;
	temp += (th->table[low].temp - th->table[high].temp) *
		(adc - th->table[high].adc) /
		(th->table[low].adc - th->table[high].adc);

	return temp;
}

static int sec_therm_read(struct device *dev, enum hwmon_sensor_types type,
			  u32 attr, int channel, long *val)
{
	struct sec_therm *th = dev_get_drvdata(dev);
	int adc, ret;

	if (type != hwmon_temp || attr != hwmon_temp_input)
		return -EOPNOTSUPP;

	ret = sec_therm_read_adc(th, &adc);
	if (ret)
		return ret;

	*val = sec_therm_adc_to_temp(th, adc) * 100;
	return 0;
}

static const struct hwmon_ops sec_therm_ops = {
	.read = sec_therm_read,
};

static const struct hwmon_channel_info * const sec_therm_channel_info[] = {
	HWMON_CHANNEL_INFO(temp, HWMON_T_INPUT),
	NULL
};

static const struct hwmon_chip_info sec_therm_chip_info = {
	.ops = &sec_therm_ops,
	.info = sec_therm_channel_info,
};

static int sec_therm_parse_table(struct sec_therm *th)
{
	struct device_node *np = th->dev->of_node;
	int adc_len, temp_len, i, ret;

	adc_len = of_property_count_elems_of_size(np, "adc_array", sizeof(u32));
	if (adc_len <= 0)
		return adc_len ? adc_len : -EINVAL;

	temp_len = of_property_count_elems_of_size(np, "temp_array", sizeof(u32));
	if (temp_len != adc_len)
		return -EINVAL;

	th->table = devm_kcalloc(th->dev, adc_len, sizeof(*th->table),
				 GFP_KERNEL);
	if (!th->table)
		return -ENOMEM;

	th->table_len = adc_len;
	for (i = 0; i < adc_len; i++) {
		u32 adc, temp;

		ret = of_property_read_u32_index(np, "adc_array", i, &adc);
		if (ret)
			return ret;
		ret = of_property_read_u32_index(np, "temp_array", i, &temp);
		if (ret)
			return ret;

		th->table[i].adc = adc;
		th->table[i].temp = temp;
	}

	return 0;
}

static int sec_therm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct sec_therm_chip *chip;
	struct sec_therm *th;
	struct device *hwmon;
	int ret;

	chip = of_device_get_match_data(dev);
	if (!chip)
		return -ENODEV;

	th = devm_kzalloc(dev, sizeof(*th), GFP_KERNEL);
	if (!th)
		return -ENOMEM;

	th->dev = dev;
	th->name = chip->name;

	ret = sec_therm_parse_table(th);
	if (ret)
		return dev_err_probe(dev, ret, "bad adc/temp table\n");

	th->chan = devm_iio_channel_get(dev, NULL);
	if (IS_ERR(th->chan))
		return dev_err_probe(dev, PTR_ERR(th->chan),
				     "no ADC channel\n");

	platform_set_drvdata(pdev, th);

	hwmon = devm_hwmon_device_register_with_info(dev, th->name, th,
						     &sec_therm_chip_info,
						     NULL);
	return PTR_ERR_OR_ZERO(hwmon);
}

static const struct sec_therm_chip sec_ap_therm = {
	.name = "sec_ap_therm",
};

static const struct sec_therm_chip sec_wf_therm = {
	.name = "sec_wf_therm",
};

static const struct of_device_id sec_therm_of_match[] = {
	{ .compatible = "samsung,sec-ap-thermistor", .data = &sec_ap_therm },
	{ .compatible = "samsung,sec-wf-thermistor", .data = &sec_wf_therm },
	{ }
};
MODULE_DEVICE_TABLE(of, sec_therm_of_match);

static struct platform_driver sec_therm_driver = {
	.probe = sec_therm_probe,
	.driver = {
		.name = "sec-thermistor",
		.of_match_table = sec_therm_of_match,
	},
};
module_platform_driver(sec_therm_driver);

MODULE_DESCRIPTION("Samsung Exynos ADC thermistors");
MODULE_LICENSE("GPL");