// SPDX-License-Identifier: GPL-2.0
/*
 * Charger of the Samsung S2MU004 IF-PMIC (Galaxy A8 2018, SM-A530F).
 *
 * The S2MU004 charger/MUIC block sits at I2C address 0x3d on i2c_1 and owns
 * VBUS detection and the charging state.  There was no mainline driver for it,
 * so the battery's status was derived from the fuel gauge's instantaneous
 * current: while a full battery tapers off the current hovers around zero and
 * the reported status flipped between "Charging" and "Discharging" on every
 * read.  Read the charger's own state instead:
 *
 *   CHG_STATUS0  bits[7:5]  wired input (VBUS): 0 no input, 3/5 charging,
 *                           2 over-voltage; any non-zero value means VBUS.
 *   CHG_STATUS1  bit0 DONE, bit1 TOP-OFF; bits[6:3] fault code, 3/4 means the
 *                charging watchdog suspended/reset charging.
 *   CHG_STATUS3  bit0 battery detected.
 *
 * ONLINE is then VBUS presence and STATUS the charge phase, neither of which
 * depends on one ambiguous current sample.  S-Boot may leave the charger's 80 s
 * watchdog enabled, so the poll kicks it and restarts charging if a watchdog
 * fault suspended it.
 *
 * The device is created as an MFD cell by the S2MU004 MUIC driver
 * (s2mu004-typec.c, which owns this I2C slave) and borrows its regmap.
 * Register meanings and the watchdog handshake are from the downstream kernel
 * (drivers/battery_v2/s2mu004_charger.c).
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* set by the CC/PD driver once a PD contract is closed */
extern unsigned int s2mu004_pd_input_ma;

/* S2MU004 charger block registers (downstream s2mu004-private.h) */
#define S2MU004_CHG_STATUS0		0x0a
#define S2MU004_CHG_STATUS1		0x0b
#define S2MU004_CHG_STATUS3		0x0d
#define S2MU004_CHG_CTRL0		0x10
#define S2MU004_CHG_CTRL2		0x12
#define S2MU004_CHG_CTRL9		0x19
#define S2MU004_CHG_CTRL13		0x1d
#define S2MU004_CHG_CTRL14		0x1e

/* CHG_STATUS0: state of the wired input */
#define S2MU004_CHGIN_MASK		GENMASK(7, 5)
#define S2MU004_CHGIN_NONE		0
#define S2MU004_CHGIN_OVP		2
#define S2MU004_CHGIN_CHARGING1		3
#define S2MU004_CHGIN_CHARGING2		5

/* CHG_STATUS1: charge phase and fault code */
#define S2MU004_CHG_SELFDISCHG		BIT(7)
#define S2MU004_CHG_FAULT_MASK		GENMASK(6, 3)
#define S2MU004_CHG_FAULT_WDT_SUSPEND	3
#define S2MU004_CHG_FAULT_WDT_RESET	4
#define S2MU004_CHG_TOPOFF		BIT(1)
#define S2MU004_CHG_DONE		BIT(0)

/* CHG_STATUS3: battery detection */
#define S2MU004_CHG_DETBAT		BIT(0)

/* CHG_CTRL0: charging enable and converter mode */
#define S2MU004_CHG_EN			BIT(7)
#define S2MU004_CHG_MODE_MASK		GENMASK(3, 0)
#define S2MU004_CHG_MODE_BUCK		0x1
#define S2MU004_CHG_MODE_CHARGING	0x3

/* CHG_CTRL13/14: charging watchdog */
#define S2MU004_CHG_WDT_EN		BIT(1)
#define S2MU004_CHG_WDT_CLR		BIT(0)

/* CHG_CTRL2: wired input current limit, 50 mA + 25 mA/step (max 0x62) */
#define S2MU004_CHG_ILIM_SHIFT		0
#define S2MU004_CHG_ILIM_MASK		GENMASK(6, 0)
/* CHG_CTRL9: fast-charge current, 25 mA/step (max 0x7d) */
#define S2MU004_CHG_ICHG_SHIFT		0
#define S2MU004_CHG_ICHG_MASK		GENMASK(6, 0)

/*
 * BC1.2 runs in the MUIC; without a limit the charger block stays at its
 * power-on default (a few hundred mA) and the phone drains faster than it
 * fills.  Read the MUIC's result and use the downstream currents per cable.
 */
#define S2MU004_CHG_MUIC_DEV1		0x62
#define S2MU004_CHG_MUIC_DCP		BIT(6)
#define S2MU004_CHG_MUIC_CDP		BIT(5)

#define S2MU004_CHG_DCP_INPUT_MA	1500
#define S2MU004_CHG_DCP_CHARGE_MA	2300
#define S2MU004_CHG_USB_INPUT_MA	500
#define S2MU004_CHG_USB_CHARGE_MA	500
/* the phone takes 18 W; at 9 V that is 2 A, so never draw more from PD */
#define S2MU004_CHG_PD_INPUT_MA		2000

#define S2MU004_CHG_POLL_MS		5000

struct s2mu004_chg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct delayed_work work;
	int online;
	int status;
};

static char *s2mu004_chg_supplied_to[] = { "s2mu005-fuel-gauge" };

static int s2mu004_chg_get_online(struct s2mu004_chg *chg, int *online)
{
	unsigned int val;
	int ret;

	ret = regmap_read(chg->regmap, S2MU004_CHG_STATUS0, &val);
	if (ret)
		return ret;

	/*
	 * Any non-zero wired-input state (normal, over-voltage, under-voltage)
	 * means a cable is attached and VBUS is present.
	 */
	*online = FIELD_GET(S2MU004_CHGIN_MASK, val) != S2MU004_CHGIN_NONE;

	return 0;
}

static int s2mu004_chg_get_status(struct s2mu004_chg *chg, int *status)
{
	unsigned int s0, s1, chgin;
	int ret;

	ret = regmap_read(chg->regmap, S2MU004_CHG_STATUS0, &s0);
	if (ret)
		return ret;
	ret = regmap_read(chg->regmap, S2MU004_CHG_STATUS1, &s1);
	if (ret)
		return ret;

	chgin = FIELD_GET(S2MU004_CHGIN_MASK, s0);

	if (chgin == S2MU004_CHGIN_NONE || (s1 & S2MU004_CHG_SELFDISCHG))
		*status = POWER_SUPPLY_STATUS_DISCHARGING;
	else if (s1 & S2MU004_CHG_DONE)
		*status = POWER_SUPPLY_STATUS_FULL;
	else if (chgin == S2MU004_CHGIN_CHARGING1 ||
		 chgin == S2MU004_CHGIN_CHARGING2 ||
		 (s1 & S2MU004_CHG_TOPOFF))
		*status = POWER_SUPPLY_STATUS_CHARGING;
	else
		*status = POWER_SUPPLY_STATUS_NOT_CHARGING;

	return 0;
}

static int s2mu004_chg_get_health(struct s2mu004_chg *chg, int *health)
{
	unsigned int val, chgin;
	int ret;

	ret = regmap_read(chg->regmap, S2MU004_CHG_STATUS0, &val);
	if (ret)
		return ret;

	chgin = FIELD_GET(S2MU004_CHGIN_MASK, val);
	if (chgin == S2MU004_CHGIN_OVP)
		*health = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else
		*health = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

static int s2mu004_chg_get_present(struct s2mu004_chg *chg, int *present)
{
	unsigned int val;
	int ret;

	ret = regmap_read(chg->regmap, S2MU004_CHG_STATUS3, &val);
	if (ret)
		return ret;

	*present = !!(val & S2MU004_CHG_DETBAT);

	return 0;
}

static int s2mu004_chg_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct s2mu004_chg *chg = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return s2mu004_chg_get_online(chg, &val->intval);
	case POWER_SUPPLY_PROP_STATUS:
		return s2mu004_chg_get_status(chg, &val->intval);
	case POWER_SUPPLY_PROP_HEALTH:
		return s2mu004_chg_get_health(chg, &val->intval);
	case POWER_SUPPLY_PROP_PRESENT:
		return s2mu004_chg_get_present(chg, &val->intval);
	default:
		return -EINVAL;
	}
}

/*
 * The block's 80 s charging watchdog is off by default, but if S-Boot left it
 * enabled it has to be kicked or the charger stops.  Only touch it when it is
 * actually enabled; a watchdog fault (STATUS1 bits[6:3]) means charging was
 * suspended, so cycle the converter off and back into charging mode.
 */
static void s2mu004_chg_kick_wdt(struct s2mu004_chg *chg)
{
	unsigned int ctrl0, ctrl13, status1, fault;

	if (regmap_read(chg->regmap, S2MU004_CHG_CTRL13, &ctrl13) ||
	    !(ctrl13 & S2MU004_CHG_WDT_EN))
		return;

	/* WDT_CLR is self-clearing */
	regmap_update_bits(chg->regmap, S2MU004_CHG_CTRL14,
			   S2MU004_CHG_WDT_CLR, S2MU004_CHG_WDT_CLR);

	if (regmap_read(chg->regmap, S2MU004_CHG_STATUS1, &status1) ||
	    regmap_read(chg->regmap, S2MU004_CHG_CTRL0, &ctrl0))
		return;

	fault = FIELD_GET(S2MU004_CHG_FAULT_MASK, status1);
	if (fault != S2MU004_CHG_FAULT_WDT_SUSPEND &&
	    fault != S2MU004_CHG_FAULT_WDT_RESET)
		return;

	/* charging was switched off on purpose: leave it alone */
	if (!(ctrl0 & S2MU004_CHG_EN))
		return;

	regmap_update_bits(chg->regmap, S2MU004_CHG_CTRL0,
			   S2MU004_CHG_MODE_MASK, S2MU004_CHG_MODE_BUCK);
	msleep(30);
	regmap_update_bits(chg->regmap, S2MU004_CHG_CTRL0,
			   S2MU004_CHG_MODE_MASK, S2MU004_CHG_MODE_CHARGING);
	regmap_set_bits(chg->regmap, S2MU004_CHG_CTRL0, S2MU004_CHG_EN);

	dev_info(chg->dev, "restarted charging after a watchdog fault\n");
}

static unsigned int s2mu004_chg_ilim_val(unsigned int ma)
{
	if (ma < 50)
		return 0;
	if (ma > 2500)
		ma = 2500;

	return (ma - 50) / 25;
}

static unsigned int s2mu004_chg_ichg_val(unsigned int ma)
{
	if (ma < 50)
		return 0;
	if (ma > 3150)
		ma = 3150;

	return ma / 25 - 1;
}

/* S-Boot does not necessarily leave these at a usable value */
static int s2mu004_chg_set_limits(struct s2mu004_chg *chg)
{
	unsigned int input_ma = S2MU004_CHG_USB_INPUT_MA;
	unsigned int charge_ma = S2MU004_CHG_USB_CHARGE_MA;
	unsigned int dev1;
	int ret;

	/* a dedicated charger wants far more than the USB defaults */
	if (!regmap_read(chg->regmap, S2MU004_CHG_MUIC_DEV1, &dev1)) {
		if (dev1 & S2MU004_CHG_MUIC_DCP) {
			input_ma = S2MU004_CHG_DCP_INPUT_MA;
			charge_ma = S2MU004_CHG_DCP_CHARGE_MA;
		} else if (dev1 & S2MU004_CHG_MUIC_CDP) {
			input_ma = S2MU004_CHG_DCP_INPUT_MA;
			charge_ma = S2MU004_CHG_DCP_INPUT_MA;
		}
	}

	/* a closed PD contract knows the current better than BC1.2 does */
	if (s2mu004_pd_input_ma) {
		input_ma = s2mu004_pd_input_ma > S2MU004_CHG_PD_INPUT_MA ?
			   S2MU004_CHG_PD_INPUT_MA : s2mu004_pd_input_ma;
		charge_ma = s2mu004_pd_input_ma > S2MU004_CHG_DCP_CHARGE_MA ?
			    S2MU004_CHG_DCP_CHARGE_MA : s2mu004_pd_input_ma;
	}

	ret = regmap_update_bits(chg->regmap, S2MU004_CHG_CTRL2,
				 S2MU004_CHG_ILIM_MASK,
				 s2mu004_chg_ilim_val(input_ma) <<
				 S2MU004_CHG_ILIM_SHIFT);
	if (ret)
		return ret;

	return regmap_update_bits(chg->regmap, S2MU004_CHG_CTRL9,
				  S2MU004_CHG_ICHG_MASK,
				  s2mu004_chg_ichg_val(charge_ma) <<
				  S2MU004_CHG_ICHG_SHIFT);
}

static void s2mu004_chg_update(struct s2mu004_chg *chg)
{
	int online, status;

	if (s2mu004_chg_get_online(chg, &online) ||
	    s2mu004_chg_get_status(chg, &status))
		return;

	if (online == chg->online && status == chg->status)
		return;

	/* a cable just came in: ask for the full input current */
	if (online)
		s2mu004_chg_set_limits(chg);

	chg->online = online;
	chg->status = status;
	dev_info(chg->dev, "VBUS %s, status %d\n",
		 online ? "on" : "off", status);
	power_supply_changed(chg->psy);
}

static void s2mu004_chg_work(struct work_struct *work)
{
	struct s2mu004_chg *chg = container_of(to_delayed_work(work),
					       struct s2mu004_chg, work);

	s2mu004_chg_kick_wdt(chg);
	s2mu004_chg_update(chg);
	/* re-apply every poll: a PD contract can close after VBUS came up */
	if (chg->online)
		s2mu004_chg_set_limits(chg);

	schedule_delayed_work(&chg->work, msecs_to_jiffies(S2MU004_CHG_POLL_MS));
}

static const enum power_supply_property s2mu004_chg_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
};

static const struct power_supply_desc s2mu004_chg_desc = {
	.name = "s2mu004-charger",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = s2mu004_chg_properties,
	.num_properties = ARRAY_SIZE(s2mu004_chg_properties),
	.get_property = s2mu004_chg_get_property,
};

static int s2mu004_chg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config psy_cfg = {};
	struct s2mu004_chg *chg;
	int ret;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->regmap = dev_get_regmap(dev->parent, NULL);
	if (!chg->regmap)
		return dev_err_probe(dev, -ENODEV, "no parent regmap\n");

	chg->online = -1;
	chg->status = -1;
	platform_set_drvdata(pdev, chg);

	psy_cfg.drv_data = chg;
	psy_cfg.supplied_to = s2mu004_chg_supplied_to;
	psy_cfg.num_supplicants = ARRAY_SIZE(s2mu004_chg_supplied_to);
	chg->psy = devm_power_supply_register(dev, &s2mu004_chg_desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(dev, PTR_ERR(chg->psy),
				     "failed to register power supply\n");

	ret = devm_delayed_work_autocancel(dev, &chg->work, s2mu004_chg_work);
	if (ret)
		return ret;

	/* a charger may already be in: give it a real input current limit */
	s2mu004_chg_set_limits(chg);
	s2mu004_chg_kick_wdt(chg);
	s2mu004_chg_update(chg);
	schedule_delayed_work(&chg->work, msecs_to_jiffies(S2MU004_CHG_POLL_MS));

	return 0;
}

static struct platform_driver s2mu004_chg_driver = {
	.driver = {
		.name = "s2mu004-charger",
	},
	.probe = s2mu004_chg_probe,
};
module_platform_driver(s2mu004_chg_driver);

MODULE_AUTHOR("NotAndrej");
MODULE_DESCRIPTION("Samsung S2MU004 IF-PMIC charger");
MODULE_LICENSE("GPL");