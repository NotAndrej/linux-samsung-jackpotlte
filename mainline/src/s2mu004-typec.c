// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S2MU004 USB Type-C support for the Galaxy A8 (2018).
 *
 * The charger/MUIC block at 0x3d on i2c_1 routes D+/D- to the AP and VBUS to
 * the charger. The USB-PD/CC block at 0x3c on i2c_0 watches the CC lines and
 * negotiates a sink contract for charging. The port is device-only: OTG host
 * mode is removed because it breaks MTP.
 *
 * Register meanings and thresholds are from the downstream kernel
 * (drivers/muic/s2mu004*, drivers/ccic/s2mu004-usbpd.c,
 * drivers/battery_v2/s2mu004_charger.c) and match the old initramfs pokes.
 */

#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/mfd/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/workqueue.h>
#include <linux/regmap.h>

/* ------------------------------------------------------------------ */
/* S2MU004 charger/MUIC block (0x3d, i2c_1)                            */
/* ------------------------------------------------------------------ */

#define S2MU004_PMIC_MUIC_INT1M		0x08
#define S2MU004_PMIC_MUIC_INT2M		0x09
#define S2MU004_PMIC_MUIC_CTRL1		0xc7
#define S2MU004_PMIC_MUIC_SW_CTRL	0xca
#define S2MU004_PMIC_MUIC_RID_CTRL	0xcc

/*
 * MUIC_CTRL1: switch-open, switching-wait and interrupt-mask cleared; the
 * manual switch is enabled separately. MUIC_SW_CTRL 0x26 is D+/D- to USB
 * (0x24) and VBUS to the charger (0x02), the value the downstream driver and
 * the old initramfs poke both use.
 */
#define S2MU004_PMIC_MUIC_CTRL_MASK	0x13
#define S2MU004_PMIC_MUIC_CTRL_MANUAL	BIT(2)
#define S2MU004_PMIC_MUIC_SW_USB	0x26

struct s2mu004_muic {
	struct device *dev;
	struct i2c_client *client;
	struct regmap *regmap;
};

/* One-time MUIC setup: the D+/D- switch straight to the AP, VBUS to charger */
static int s2mu004_muic_hw_init(struct s2mu004_muic *muic)
{
	struct regmap *map = muic->regmap;
	int ret;

	ret = regmap_update_bits(map, S2MU004_PMIC_MUIC_RID_CTRL,
				 BIT(1), BIT(1)) ?:
	      regmap_update_bits(map, S2MU004_PMIC_MUIC_INT1M,
				 BIT(5), BIT(5)) ?:
	      regmap_update_bits(map, S2MU004_PMIC_MUIC_INT2M,
				 BIT(2), BIT(2)) ?:
	      regmap_update_bits(map, 0xda, BIT(4), 0) ?:
	      regmap_write(map, S2MU004_PMIC_MUIC_CTRL1,
			   S2MU004_PMIC_MUIC_CTRL_MASK) ?:
	      regmap_write(map, 0xd8, 0x84) ?:
	      regmap_write(map, 0x2c, 0x55) ?:
	      regmap_write(map, 0xc3, 0x88) ?:
	      regmap_write(map, 0x4b, 0x00) ?:
	      regmap_write(map, 0x49, 0x00) ?:
	      regmap_write(map, 0x4a, 0x00) ?:
	      regmap_write(map, 0x5f, 0x01) ?:
	      regmap_update_bits(map, S2MU004_PMIC_MUIC_CTRL1,
				 S2MU004_PMIC_MUIC_CTRL_MANUAL,
				 S2MU004_PMIC_MUIC_CTRL_MANUAL) ?:
	      regmap_write(map, S2MU004_PMIC_MUIC_SW_CTRL,
			   S2MU004_PMIC_MUIC_SW_USB);
	if (ret)
		dev_err(muic->dev, "failed to set up the MUIC: %d\n", ret);

	return ret;
}

static const struct regmap_config s2mu004_pmic_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

/*
 * The same I2C slave also carries the RGB notification LED block (LED_EN at
 * 0x39, one current register per colour). It has no DT node of its own; the
 * board node asks for it with "samsung,rgb-led" and the LED driver borrows
 * this MUIC's regmap.
 */
static const struct mfd_cell s2mu004_led_cells[] = {
	{ .name = "s2mu004-rgb" },
};

/* the charger block of the same chip, opted in with "samsung,charger" */
static const struct mfd_cell s2mu004_charger_cells[] = {
	{ .name = "s2mu004-charger" },
};

static int s2mu004_muic_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct device_node *np = dev->of_node;
	struct s2mu004_muic *muic;
	int ret;

	muic = devm_kzalloc(dev, sizeof(*muic), GFP_KERNEL);
	if (!muic)
		return -ENOMEM;

	muic->dev = dev;
	muic->client = client;
	muic->regmap = devm_regmap_init_i2c(client, &s2mu004_pmic_regmap_config);
	if (IS_ERR(muic->regmap))
		return dev_err_probe(dev, PTR_ERR(muic->regmap),
				     "failed to init regmap\n");

	i2c_set_clientdata(client, muic);

	if (of_property_read_bool(np, "samsung,rgb-led")) {
		ret = devm_mfd_add_devices(dev, PLATFORM_DEVID_NONE,
					   s2mu004_led_cells,
					   ARRAY_SIZE(s2mu004_led_cells),
					   NULL, 0, NULL);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to add RGB LED cell\n");
	}

	if (of_property_read_bool(np, "samsung,charger")) {
		ret = devm_mfd_add_devices(dev, PLATFORM_DEVID_NONE,
					   s2mu004_charger_cells,
					   ARRAY_SIZE(s2mu004_charger_cells),
					   NULL, 0, NULL);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to add charger cell\n");
	}

	ret = s2mu004_muic_hw_init(muic);
	if (ret)
		return ret;

	return 0;
}

static const struct of_device_id s2mu004_muic_of_match[] = {
	{ .compatible = "samsung,s2mu004-muic" },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mu004_muic_of_match);

static struct i2c_driver s2mu004_muic_driver = {
	.driver = {
		.name = "s2mu004-muic",
		.of_match_table = s2mu004_muic_of_match,
	},
	.probe = s2mu004_muic_probe,
};

/* ------------------------------------------------------------------ */
/* S2MU004 USB-PD/CC block (0x3c, i2c_0)                               */
/* ------------------------------------------------------------------ */

#define S2MU004_CC_PD_CTRL		0x01
#define S2MU004_CC_PD_CTRL_2		0x02
#define S2MU004_CC_PLUG_CTRL_PORT	0x18
#define S2MU004_CC_PLUG_CTRL_MSG	0x19
#define S2MU004_CC_PLUG_SET_RD		0x1e
#define S2MU004_CC_PLUG_SET_RP		0x1f
#define S2MU004_CC_PLUG_RPRD		0x27
#define S2MU004_CC_PLUG_CC12		0x28
#define S2MU004_CC_INT_MASK0		0x3e
#define S2MU004_CC_INT_STATUS0		0xe0
#define S2MU004_CC_PLUG_MON1		0xb3
#define S2MU004_CC_PLUG_MON2		0xb4

/* PD_CTRL: firmware low-power mode (kept off so it keeps watching CC) */
#define S2MU004_CC_LPM_EN		BIT(1)
/* PD_CTRL_2: CC over-current, 575 mV */
#define S2MU004_CC_OCP_MASK		GENMASK(7, 4)
#define S2MU004_CC_OCP_575MV		0xf0
/* PLUG_CTRL_PORT: attach mode and Rp value */
#define S2MU004_CC_PORT_MODE_MASK	GENMASK(1, 0)
#define S2MU004_CC_PORT_DFP		0x1
#define S2MU004_CC_PORT_UFP		0x2
#define S2MU004_CC_PORT_DRP		0x3
#define S2MU004_CC_PORT_RP_MASK		GENMASK(5, 4)
#define S2MU004_CC_PORT_RP180		(0x2 << 4)
/* PLUG_CTRL_MSG: the role the block reports over PD */
#define S2MU004_CC_MSG_DATA_ROLE	BIT(5)
#define S2MU004_CC_MSG_POWER_ROLE	BIT(6)
/* thresholds as the vendor driver sets them */
#define S2MU004_CC_THRESHOLD_428MV	9
#define S2MU004_CC_THRESHOLD_2057MV	52
/* PLUG_MON2: attach done plus the port selection we ended up in */
#define S2MU004_CC_PR_MASK		GENMASK(3, 1)
#define S2MU004_CC_PR_SINK		0x6	/* partner is a source: we are UFP */
#define S2MU004_CC_PR_SOURCE		0xa	/* partner is a sink: we are DFP */
/* INT_STATUS4 bits we enable */
#define S2MU004_CC_INT_PLUG		BIT(5)
#define S2MU004_CC_INT_DETACH		BIT(4)
#define S2MU004_CC_INT_CC12		BIT(6)
#define S2MU004_CC_NUM_INT		7
/* the role only moves when PLUG_MON2 has agreed for this many 100 ms polls */
#define S2MU004_CC_STABLE_POLLS		3

/* PD messaging block (vendor s2mu004-usbpd spec) */
#define S2MU004_CC_MSG_SEND_CON		0x90
#define S2MU004_CC_MSG_HEADER_L		0x91
#define S2MU004_CC_MSG_OBJECT0		0x93
#define S2MU004_CC_ID_MONITOR		0xf8
#define S2MU004_CC_SEND_EN		BIT(0)
#define S2MU004_CC_OP_MODE		BIT(1)
/* INT_STATUS words, in the order the 7-byte block is read from 0xe0 */
#define S2MU004_CC_INT_ACCEPT		BIT(0)	/* word 0 */
#define S2MU004_CC_INT_GOODCRC		BIT(1)
#define S2MU004_CC_INT_PSRDY		BIT(4)	/* word 1 */
#define S2MU004_CC_INT_REJECT		BIT(5)
#define S2MU004_CC_INT_SRCCAP		BIT(5)	/* word 2 */
#define S2MU004_CC_INT_MSG_ERROR	BIT(1)	/* word 4 */

/* minimal PD sink state */
enum {
	PD_IDLE,
	PD_WAIT_SRC_CAP,
	PD_WAIT_ACCEPT,
	PD_WAIT_PSRDY,
	PD_CONTRACT,
};

struct s2mu004_cc {
	struct device *dev;
	struct i2c_client *client;
	struct mutex lock;

	bool attached;
	bool cand_attached;
	unsigned int cand_count;
	u8 last_mon2;

	int pd_state;
	unsigned int pd_ma;

	struct delayed_work poll_work;
	struct dentry *debugfs;
};

static int s2mu004_cc_read(struct s2mu004_cc *cc, u8 reg)
{
	return i2c_smbus_read_byte_data(cc->client, reg);
}

static int s2mu004_cc_write(struct s2mu004_cc *cc, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(cc->client, reg, val);
}

static int s2mu004_cc_update_bits(struct s2mu004_cc *cc, u8 reg, u8 mask, u8 val)
{
	int old = s2mu004_cc_read(cc, reg);

	if (old < 0)
		return old;

	return s2mu004_cc_write(cc, reg, (old & ~mask) | (val & mask));
}

/* raw dump of PLUG_CTRL_PORT..PLUG_MON2 for debugging */
static int s2mu004_cc_regs_show(struct seq_file *m, void *unused)
{
	struct s2mu004_cc *cc = m->private;
	static const u8 regs[] = { 0x01, 0x02, 0x18, 0x19, 0x1e, 0x1f, 0x27,
				   0x28, 0xb3, 0xb4, 0xe4 };
	int i, val;

	mutex_lock(&cc->lock);
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		val = s2mu004_cc_read(cc, regs[i]);
		if (val < 0)
			seq_printf(m, "%02x: read failed %d\n", regs[i], val);
		else
			seq_printf(m, "%02x: %02x\n", regs[i], val);
	}
	mutex_unlock(&cc->lock);

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(s2mu004_cc_regs);

/* the charger driver polls this; non-zero once a PD contract is closed */
unsigned int s2mu004_pd_input_ma;
EXPORT_SYMBOL_GPL(s2mu004_pd_input_ma);

/* --- minimal USB-PD sink: just enough for a charger to close a 5 V contract --- */

static int s2mu004_cc_pd_send(struct s2mu004_cc *cc, u16 header, u32 *obj, int n)
{
	u8 hdr[2] = { header & 0xff, header >> 8 };
	int id, i;

	id = s2mu004_cc_read(cc, S2MU004_CC_ID_MONITOR);
	if (id >= 0)
		hdr[1] |= (id & 7) << 1;

	if (i2c_smbus_write_i2c_block_data(cc->client, S2MU004_CC_MSG_HEADER_L, 2, hdr))
		return -EIO;

	for (i = 0; i < n; i++) {
		u8 b[4] = { (u8)obj[i], (u8)(obj[i] >> 8),
			    (u8)(obj[i] >> 16), (u8)(obj[i] >> 24) };

		if (i2c_smbus_write_i2c_block_data(cc->client,
						   S2MU004_CC_MSG_OBJECT0 + 4 * i,
						   4, b))
			return -EIO;
	}

	s2mu004_cc_write(cc, S2MU004_CC_MSG_SEND_CON,
			 S2MU004_CC_OP_MODE | S2MU004_CC_SEND_EN);
	usleep_range(1000, 1500);
	s2mu004_cc_write(cc, S2MU004_CC_MSG_SEND_CON, S2MU004_CC_OP_MODE);

	return 0;
}

static void s2mu004_cc_pd_attach(struct s2mu004_cc *cc)
{
	u8 mask[7] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

	/* PD messaging only runs with the block's low-power mode off */
	s2mu004_cc_update_bits(cc, S2MU004_CC_PD_CTRL, S2MU004_CC_LPM_EN, 0);
	/* we are the sink: UFP, power role sink */
	s2mu004_cc_update_bits(cc, S2MU004_CC_PLUG_CTRL_MSG,
			       S2MU004_CC_MSG_DATA_ROLE | S2MU004_CC_MSG_POWER_ROLE, 0);

	mask[0] &= ~(S2MU004_CC_INT_ACCEPT | S2MU004_CC_INT_GOODCRC);
	mask[1] &= ~(S2MU004_CC_INT_PSRDY | S2MU004_CC_INT_REJECT);
	mask[2] &= ~S2MU004_CC_INT_SRCCAP;
	mask[4] &= ~(S2MU004_CC_INT_PLUG | S2MU004_CC_INT_DETACH);
	i2c_smbus_write_i2c_block_data(cc->client, S2MU004_CC_INT_MASK0, 7, mask);

	cc->pd_state = PD_WAIT_SRC_CAP;
}

static void s2mu004_cc_pd_src_cap(struct s2mu004_cc *cc)
{
	u8 hdr[2];
	u32 pdo[7];
	u32 rdo;
	int n, i, pos = -1, ma = 0, mv = 0, best = 0;

	if (i2c_smbus_read_i2c_block_data(cc->client, S2MU004_CC_MSG_HEADER_L,
					  2, hdr) < 0)
		return;

	n = ((hdr[1] << 8 | hdr[0]) >> 12) & 0x7;
	if (!n || n > (int)ARRAY_SIZE(pdo))
		return;

	for (i = 0; i < n; i++) {
		u8 b[4];

		if (i2c_smbus_read_i2c_block_data(cc->client,
						  S2MU004_CC_MSG_OBJECT0 + 4 * i,
						  4, b) < 0)
			return;
		pdo[i] = (u32)b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 |
			 (u32)b[3] << 24;
	}

	/* most powerful fixed supply up to 9 V, the PMIC's charging ceiling */
	for (i = 0; i < n; i++) {
		int v, c;

		if (((pdo[i] >> 30) & 3) != 0)
			continue;
		v = ((pdo[i] >> 10) & 0x3ff) * 50;
		c = (pdo[i] & 0x3ff) * 10;
		if (v < 5000 || v > 9000 || c <= 0)
			continue;
		if (v * c > best) {
			best = v * c;
			pos = i + 1;
			mv = v;
			ma = c;
		}
	}
	if (pos < 0)
		return;

	dev_info(cc->dev, "PD: requesting %d mV, %d mA\n", mv, ma);
	rdo = (u32)pos << 28 | ((ma / 10) << 10) | (ma / 10);
	if (!s2mu004_cc_pd_send(cc, 0x1042 /* Request, 1 obj, PD2.0 */, &rdo, 1)) {
		cc->pd_ma = ma;
		cc->pd_state = PD_WAIT_ACCEPT;
	}
}

static void s2mu004_cc_pd_update(struct s2mu004_cc *cc, const u8 *status)
{
	if ((status[0] & S2MU004_CC_INT_ACCEPT) && cc->pd_state == PD_WAIT_ACCEPT)
		cc->pd_state = PD_WAIT_PSRDY;

	if ((status[1] & S2MU004_CC_INT_PSRDY) && cc->pd_state == PD_WAIT_PSRDY) {
		cc->pd_state = PD_CONTRACT;
		dev_info(cc->dev, "PD: contract closed at %d mA\n", cc->pd_ma);
	}

	if (cc->pd_state == PD_WAIT_SRC_CAP && (status[2] & S2MU004_CC_INT_SRCCAP))
		s2mu004_cc_pd_src_cap(cc);

	if ((status[1] & S2MU004_CC_INT_REJECT) ||
	    (status[4] & S2MU004_CC_INT_MSG_ERROR))
		cc->pd_state = PD_IDLE;

	s2mu004_pd_input_ma = cc->pd_state == PD_CONTRACT ? cc->pd_ma : 0;
}

/*
 * Read the 7 interrupt status words (reading clears them), then let PLUG_MON2
 * say whether a source is attached (SINK: we are the UFP). The role is
 * debounced over a few polls. The port is always kept in UFP mode: OTG host
 * mode is intentionally disabled because it breaks MTP.
 */
static void s2mu004_cc_update(struct s2mu004_cc *cc)
{
	u8 status[S2MU004_CC_NUM_INT];
	bool attached;
	int mon2, ret;

	mutex_lock(&cc->lock);

	ret = i2c_smbus_read_i2c_block_data(cc->client, S2MU004_CC_INT_STATUS0,
					    S2MU004_CC_NUM_INT, status);
	if (ret < 0)
		dev_err(cc->dev, "failed to read the interrupts: %d\n", ret);
	else if (cc->pd_state != PD_IDLE)
		s2mu004_cc_pd_update(cc, status);

	mon2 = s2mu004_cc_read(cc, S2MU004_CC_PLUG_MON2);
	if (mon2 < 0) {
		dev_err(cc->dev, "failed to read PLUG_MON2: %d\n", mon2);
		mutex_unlock(&cc->lock);
		return;
	}

	/* one sample is not trusted: the role only moves after a few polls */
	attached = (mon2 & S2MU004_CC_PR_MASK) == S2MU004_CC_PR_SINK;
	if (attached == cc->cand_attached)
		cc->cand_count++;
	else {
		cc->cand_attached = attached;
		cc->cand_count = 1;
	}

	if (cc->cand_count < S2MU004_CC_STABLE_POLLS) {
		mutex_unlock(&cc->lock);
		return;
	}

	if (mon2 != cc->last_mon2) {
		dev_info(cc->dev,
			 "PLUG_MON2 0x%02x: %s (int4 0x%02x 0x%02x 0x%02x 0x%02x 0x%02x)\n",
			 mon2, attached ? "device" : "detached",
			 status[0], status[1], status[2], status[3], status[4]);
		cc->last_mon2 = mon2;
	}

	if (attached == cc->attached) {
		mutex_unlock(&cc->lock);
		return;
	}
	cc->attached = attached;

	if (attached) {
		s2mu004_cc_pd_attach(cc);
	} else {
		s2mu004_cc_update_bits(cc, S2MU004_CC_PLUG_CTRL_MSG,
				       S2MU004_CC_MSG_DATA_ROLE | S2MU004_CC_MSG_POWER_ROLE, 0);
		cc->pd_state = PD_IDLE;
		s2mu004_pd_input_ma = 0;
	}

	mutex_unlock(&cc->lock);
}

static irqreturn_t s2mu004_cc_irq(int irq, void *data)
{
	s2mu004_cc_update(data);

	return IRQ_HANDLED;
}

static void s2mu004_cc_poll(struct work_struct *work)
{
	struct s2mu004_cc *cc =
		container_of(work, struct s2mu004_cc, poll_work.work);

	/* The MUIC IRQ stops firing after boot, so poll the attach state. */
	s2mu004_cc_update(cc);
	schedule_delayed_work(&cc->poll_work, msecs_to_jiffies(100));
}

static int s2mu004_cc_hw_init(struct s2mu004_cc *cc)
{
	u8 mask[S2MU004_CC_NUM_INT] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	int ret;

	mask[4] &= ~(S2MU004_CC_INT_PLUG | S2MU004_CC_INT_DETACH |
		     S2MU004_CC_INT_CC12);

	ret = s2mu004_cc_update_bits(cc, S2MU004_CC_PD_CTRL_2,
				     S2MU004_CC_OCP_MASK, S2MU004_CC_OCP_575MV) ?:
	      s2mu004_cc_write(cc, S2MU004_CC_PLUG_SET_RD,
			       S2MU004_CC_THRESHOLD_428MV) ?:
	      s2mu004_cc_write(cc, S2MU004_CC_PLUG_SET_RP,
			       S2MU004_CC_THRESHOLD_2057MV) ?:
	      s2mu004_cc_write(cc, S2MU004_CC_PLUG_RPRD, 0x00) ?:
	      s2mu004_cc_write(cc, S2MU004_CC_PLUG_CC12, 0x00) ?:
	      /* leave the firmware's low-power mode */
	      s2mu004_cc_update_bits(cc, S2MU004_CC_PD_CTRL, S2MU004_CC_LPM_EN, 0) ?:
	      s2mu004_cc_update_bits(cc, S2MU004_CC_PLUG_CTRL_MSG,
				     S2MU004_CC_MSG_DATA_ROLE | S2MU004_CC_MSG_POWER_ROLE, 0) ?:
	      s2mu004_cc_update_bits(cc, S2MU004_CC_PLUG_CTRL_PORT,
				     S2MU004_CC_PORT_MODE_MASK, S2MU004_CC_PORT_UFP) ?:
	      i2c_smbus_write_i2c_block_data(cc->client, S2MU004_CC_INT_MASK0,
					     S2MU004_CC_NUM_INT, mask);
	if (ret < 0)
		dev_err(cc->dev, "failed to initialise the CC block: %d\n", ret);

	return ret;
}

static int s2mu004_cc_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s2mu004_cc *cc;
	int ret;

	cc = devm_kzalloc(dev, sizeof(*cc), GFP_KERNEL);
	if (!cc)
		return -ENOMEM;

	cc->dev = dev;
	cc->client = client;
	cc->last_mon2 = 0xff;
	mutex_init(&cc->lock);
	i2c_set_clientdata(client, cc);

	ret = s2mu004_cc_hw_init(cc);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(dev, client->irq, NULL, s2mu004_cc_irq,
					IRQF_ONESHOT, dev_name(dev), cc);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request IRQ\n");

	cc->debugfs = debugfs_create_dir("s2mu004-cc", NULL);
	debugfs_create_file("regs", 0400, cc->debugfs, cc, &s2mu004_cc_regs_fops);

	INIT_DELAYED_WORK(&cc->poll_work, s2mu004_cc_poll);
	schedule_delayed_work(&cc->poll_work, msecs_to_jiffies(100));

	/* a cable already in place raised its interrupt before we were here */
	s2mu004_cc_update(cc);

	device_init_wakeup(dev, true);

	return 0;
}

static void s2mu004_cc_remove(struct i2c_client *client)
{
	struct s2mu004_cc *cc = i2c_get_clientdata(client);

	cancel_delayed_work_sync(&cc->poll_work);
	debugfs_remove_recursive(cc->debugfs);
}

static const struct of_device_id s2mu004_cc_of_match[] = {
	{ .compatible = "samsung,s2mu004-usbpd" },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mu004_cc_of_match);

static struct i2c_driver s2mu004_cc_driver = {
	.driver = {
		.name = "s2mu004-usbpd",
		.of_match_table = s2mu004_cc_of_match,
	},
	.probe = s2mu004_cc_probe,
	.remove = s2mu004_cc_remove,
};

static int __init s2mu004_typec_init(void)
{
	int ret;

	ret = i2c_add_driver(&s2mu004_muic_driver);
	if (ret)
		return ret;

	ret = i2c_add_driver(&s2mu004_cc_driver);
	if (ret)
		i2c_del_driver(&s2mu004_muic_driver);

	return ret;
}
module_init(s2mu004_typec_init);

static void __exit s2mu004_typec_exit(void)
{
	i2c_del_driver(&s2mu004_cc_driver);
	i2c_del_driver(&s2mu004_muic_driver);
}
module_exit(s2mu004_typec_exit);

MODULE_DESCRIPTION("Samsung S2MU004 USB-C MUIC and CC controller");
MODULE_LICENSE("GPL");
