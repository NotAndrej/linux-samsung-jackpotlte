// SPDX-License-Identifier: GPL-2.0-only
/*
 * KMS on the Exynos 7885/7904 display path left running by the bootloader.
 *
 * S-Boot sets up everything (DECON0 in video mode, DSIM, the panel) and scans
 * out its splash buffer through DPU DMA channel G0. This driver keeps that
 * configuration and only exposes it as KMS: one CRTC/plane/connector with
 * the bootloader's mode and pixel format. A page flip writes the
 * framebuffer's address into the G0 base address register; DECON latches it
 * with a shadow update at the next frame start, which also raises the
 * interrupt used for vblank events.
 *
 * Buffers are physically contiguous (GEM DMA): with the DPU SysMMU in bypass
 * the DMA reads physical addresses.
 *
 * With the DT variant set the plane advertises an Arm AFBC modifier so the
 * compositor allocates its scanout surface compressed, and a flip toggles
 * IDMA_IN_CON.IDMA_AFBC_EN. Only the GF/VGF IDMA channels have the AFBC
 * decoder; S-Boot leaves this window (WIN3) on G0, which does not, so the
 * variant is off until the scanout is moved to GF.
 *
 * A second DT knob, "samsung,scanout-format", picks the IDMA input format:
 * absent or 8888 keeps XRGB8888, 565 makes the plane RGB565 (half the scanout
 * read bandwidth). The DECON dither block only ever reduces bit depth (a
 * panel-side down-dither), so it cannot hide the banding of 5/6-bit content;
 * RGB565 runs without it.
 */

#include <linux/aperture.h>
#include <linux/backlight.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modes.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

/* DECON0 */
#define GLOBAL_CONTROL			0x0000
#define GLOBAL_CONTROL_RUN_STATUS	BIT(4)
#define INTERRUPT_ENABLE		0x0040
#define INT_EN				BIT(0)
#define FRAME_START_INT_EN		BIT(12)
#define INTERRUPT_PENDING		0x004c
#define FRAME_START_INT_PEND		BIT(12)
#define SHADOW_REG_UPDATE_REQ		0x0060
#define SHADOW_REG_UPDATE_REQ_GLOBAL	BIT(31)
#define SHADOW_REG_UPDATE_REQ_WINS	0xf

/* DPU DMA, IDMA channel G0 (WIN3; AFBC is GF/VGF only) */
#define IDMA_IN_CON			0x0008
#define IDMA_IMG_FORMAT(v)		((v) << 11)
#define IDMA_IMG_FORMAT_MASK		(0x1f << 11)
#define IDMA_IMG_FORMAT_XRGB8888	4
#define IDMA_IMG_FORMAT_RGB565		8
#define IDMA_AFBC_EN			BIT(7)
#define IDMA_SRC_SIZE			0x0010
#define IDMA_SRC_SIZE_H(v)		(((v) >> 16) & 0x3fff)
#define IDMA_SRC_SIZE_W(v)		((v) & 0x3fff)
#define IDMA_SRC_OFFSET			0x0014
#define IDMA_IMG_SIZE			0x0018
#define IDMA_IMG_W(v)			((v) & 0x1fff)
#define IDMA_IN_BASE_ADDR_Y		0x0040
#define IDMA_IN_BASE_ADDR_C		0x0044

#define SHADOW_UPDATE	(SHADOW_REG_UPDATE_REQ_GLOBAL | SHADOW_REG_UPDATE_REQ_WINS)

/* jackpotlte: start scanout left stopped by S-Boot */
#define HW_SW_TRIG_CONTROL		0x0070
#define HW_SW_TRIG_CONTROL_START	0x1281

struct decon7885 {
	struct drm_device drm;
	struct drm_simple_display_pipe pipe;
	struct drm_connector connector;
	struct drm_display_mode mode;

	void __iomem *regs;
	void __iomem *idma;
	struct backlight_device *backlight;

	/* the bootloader's buffer, black; shown while the CRTC is off */
	phys_addr_t boot_fb;

	/* AFBC scanout modifier from the DT, or DRM_FORMAT_MOD_LINEAR */
	u64 afbc_modifier;

	/*
	 * Optional floor for the ACPM "mif" (memory bus) clock, in Hz. The
	 * clock provider only appears once the fvp firmware has been loaded
	 * from the rootfs, so the floor is applied from a retrying work
	 * instead of holding up the display probe.
	 */
	unsigned long mif_rate;
	unsigned int mif_retries;
	struct delayed_work mif_work;

	/* flip completion, sent at the frame start that latched it */
	struct drm_pending_vblank_event *event;	/* under drm.event_lock */
	bool vblank_enabled;
};

#define to_decon(d) container_of(d, struct decon7885, drm)

static void decon_scanout(struct decon7885 *decon, dma_addr_t addr, u32 pitch,
			  u32 format, bool afbc)
{
	u32 w = decon->mode.hdisplay;
	u32 h = decon->mode.vdisplay;
	u32 bpp = format == DRM_FORMAT_RGB565 ? 2 : 4;
	u32 fmt = format == DRM_FORMAT_RGB565 ? IDMA_IMG_FORMAT_RGB565 :
						IDMA_IMG_FORMAT_XRGB8888;
	u32 sh = afbc ? ALIGN(h, 16) : h;
	u32 in_con;

	/*
	 * IDMA reads rows of SRC_SIZE width (the buffer pitch in pixels) and
	 * crops to IMG_SIZE (the visible width). Programming these lets G0
	 * scan out buffers whose pitch is not exactly hdisplay*bpp, which is
	 * every GPU/GBM buffer (Mesa aligns the linear stride to 64).
	 *
	 * With AFBC the "pitch" GBM reports is the AFBC row pitch, so pitch/bpp
	 * is the superblock-aligned width; the allocated height is rounded up
	 * to a superblock row. The decoder also needs the (equal) body base
	 * address and the enable bit.
	 */
	writel((sh << 16) | (pitch / bpp), decon->idma + IDMA_SRC_SIZE);
	writel((h << 16) | w, decon->idma + IDMA_IMG_SIZE);
	writel(0, decon->idma + IDMA_SRC_OFFSET);
	writel(lower_32_bits(addr), decon->idma + IDMA_IN_BASE_ADDR_Y);

	in_con = readl(decon->idma + IDMA_IN_CON);
	in_con &= ~IDMA_IMG_FORMAT_MASK;
	in_con |= IDMA_IMG_FORMAT(fmt);
	if (afbc) {
		writel(lower_32_bits(addr), decon->idma + IDMA_IN_BASE_ADDR_C);
		in_con |= IDMA_AFBC_EN;
	} else {
		in_con &= ~IDMA_AFBC_EN;
	}
	writel(in_con, decon->idma + IDMA_IN_CON);

	writel(SHADOW_UPDATE, decon->regs + SHADOW_REG_UPDATE_REQ);
}

static irqreturn_t decon_frame_start_irq(int irq, void *arg)
{
	struct decon7885 *decon = arg;
	struct drm_crtc *crtc = &decon->pipe.crtc;
	u32 pend = readl(decon->regs + INTERRUPT_PENDING);

	if (!(pend & FRAME_START_INT_PEND))
		return IRQ_NONE;
	writel(FRAME_START_INT_PEND, decon->regs + INTERRUPT_PENDING);

	if (READ_ONCE(decon->vblank_enabled))
		drm_crtc_handle_vblank(crtc);

	spin_lock(&decon->drm.event_lock);
	/* an update requested too late for this frame is latched by the next */
	if (decon->event &&
	    !(readl(decon->regs + SHADOW_REG_UPDATE_REQ) & SHADOW_UPDATE)) {
		drm_crtc_send_vblank_event(crtc, decon->event);
		decon->event = NULL;
	}
	spin_unlock(&decon->drm.event_lock);

	return IRQ_HANDLED;
}

static enum drm_mode_status decon_mode_valid(struct drm_simple_display_pipe *pipe,
					     const struct drm_display_mode *mode)
{
	struct decon7885 *decon = to_decon(pipe->crtc.dev);

	return drm_mode_match(mode, &decon->mode, DRM_MODE_MATCH_TIMINGS) ?
	       MODE_OK : MODE_BAD;
}

static int decon_check(struct drm_simple_display_pipe *pipe,
		       struct drm_plane_state *plane_state,
		       struct drm_crtc_state *crtc_state)
{
	struct decon7885 *decon = to_decon(pipe->crtc.dev);
	struct drm_framebuffer *fb = plane_state->fb;

	/*
	 * G0 reads rows of the pitch (programmed into SRC_SIZE) and crops to
	 * the panel width, so any bpp-aligned pitch at least as wide as the
	 * panel works. Mesa's linear buffers are 64-aligned (1088 px for the
	 * 1080 panel); requiring pitch == hdisplay * bpp rejected them.
	 *
	 * An AFBC buffer's "pitch" is the AFBC row pitch, not a linear stride,
	 * so the linear check does not apply (the modifier itself is validated
	 * against the plane's list by the DRM core).
	 */
	if (fb && fb->modifier == DRM_FORMAT_MOD_LINEAR &&
	    fb->pitches[0] < decon->mode.hdisplay * fb->format->cpp[0])
		return -EINVAL;
	return 0;
}

static void decon_enable(struct drm_simple_display_pipe *pipe,
			 struct drm_crtc_state *crtc_state,
			 struct drm_plane_state *plane_state)
{
	struct decon7885 *decon = to_decon(pipe->crtc.dev);

	drm_crtc_vblank_on(&pipe->crtc);
	if (decon->backlight)
		backlight_enable(decon->backlight);
}

static void decon_disable(struct drm_simple_display_pipe *pipe)
{
	struct decon7885 *decon = to_decon(pipe->crtc.dev);

	if (decon->backlight)
		backlight_disable(decon->backlight);
	/* the plane's buffer may go away: show black until the next enable */
	decon_scanout(decon, decon->boot_fb, decon->mode.hdisplay * 4,
		      DRM_FORMAT_XRGB8888, false);
	drm_crtc_vblank_off(&pipe->crtc);
}

static void decon_update(struct drm_simple_display_pipe *pipe,
			 struct drm_plane_state *old_state)
{
	struct decon7885 *decon = to_decon(pipe->crtc.dev);
	struct drm_crtc *crtc = &pipe->crtc;
	struct drm_plane_state *state = pipe->plane.state;
	struct drm_pending_vblank_event *event = crtc->state->event;
	bool active = crtc->state->active;

	if (active && state->fb)
		decon_scanout(decon, drm_fb_dma_get_gem_addr(state->fb, state, 0),
			      state->fb->pitches[0], state->fb->format->format,
			      state->fb->modifier != DRM_FORMAT_MOD_LINEAR);

	if (!event)
		return;
	crtc->state->event = NULL;

	spin_lock_irq(&decon->drm.event_lock);
	if (decon->event)
		drm_crtc_send_vblank_event(crtc, decon->event);
	decon->event = NULL;
	if (active)
		decon->event = event;
	else
		drm_crtc_send_vblank_event(crtc, event);
	spin_unlock_irq(&decon->drm.event_lock);
}

static int decon_enable_vblank(struct drm_simple_display_pipe *pipe)
{
	WRITE_ONCE(to_decon(pipe->crtc.dev)->vblank_enabled, true);
	return 0;
}

static void decon_disable_vblank(struct drm_simple_display_pipe *pipe)
{
	WRITE_ONCE(to_decon(pipe->crtc.dev)->vblank_enabled, false);
}

static const struct drm_simple_display_pipe_funcs decon_pipe_funcs = {
	.mode_valid = decon_mode_valid,
	.check = decon_check,
	.enable = decon_enable,
	.disable = decon_disable,
	.update = decon_update,
	.enable_vblank = decon_enable_vblank,
	.disable_vblank = decon_disable_vblank,
};

static int decon_get_modes(struct drm_connector *connector)
{
	struct decon7885 *decon = to_decon(connector->dev);

	return drm_connector_helper_get_modes_fixed(connector, &decon->mode);
}

static const struct drm_connector_helper_funcs decon_connector_helper_funcs = {
	.get_modes = decon_get_modes,
};

static const struct drm_connector_funcs decon_connector_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_mode_config_funcs decon_mode_config_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static const u32 decon_formats[] = {
	DRM_FORMAT_XRGB8888,
};

static const u32 decon_formats_565[] = {
	DRM_FORMAT_RGB565,
};

/*
 * The AFBC scanout variant comes from the DT ("samsung,afbc-variant"): absent
 * or 0 stays linear, 1..4 pick an Arm AFBC modifier. The IDMA has no register
 * describing the layout, so which variant it accepts has to be confirmed on
 * the panel; panfrost on the G71 (Bifrost v6) can produce all of these. This
 * only decodes on the GF/VGF channels, not the G0 this window uses.
 */
static u64 decon_afbc_modifier(u32 variant)
{
	switch (variant) {
	case 1:
		return DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
					       AFBC_FORMAT_MOD_SPARSE);
	case 2:
		return DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
					       AFBC_FORMAT_MOD_SPARSE |
					       AFBC_FORMAT_MOD_SPLIT);
	case 3:
		return DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
					       AFBC_FORMAT_MOD_SPARSE |
					       AFBC_FORMAT_MOD_YTR);
	case 4:
		return DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
					       AFBC_FORMAT_MOD_SPARSE);
	default:
		return DRM_FORMAT_MOD_LINEAR;
	}
}

DEFINE_DRM_GEM_DMA_FOPS(decon_fops);

static const struct drm_driver decon_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.name = "exynos7885-decon",
	.desc = "Exynos 7885 DECON (bootloader setup)",
	.major = 1,
	.minor = 0,
	.fops = &decon_fops,
	DRM_GEM_DMA_DRIVER_OPS,
	DRM_FBDEV_DMA_DRIVER_OPS,
};

/* nominal timings around the bootloader's active area; the panel runs at 60 Hz */
static void decon_init_mode(struct decon7885 *decon, u32 width, u32 height)
{
	struct drm_display_mode *mode = &decon->mode;
	struct device_node *np = decon->drm.dev->of_node;
	u32 mm;

	mode->hdisplay = width;
	mode->hsync_start = width + 40;
	mode->hsync_end = width + 50;
	mode->htotal = width + 100;
	mode->vdisplay = height;
	mode->vsync_start = height + 8;
	mode->vsync_end = height + 10;
	mode->vtotal = height + 20;
	mode->clock = mode->htotal * mode->vtotal * 60 / 1000;
	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	if (!of_property_read_u32(np, "width-mm", &mm))
		mode->width_mm = mm;
	if (!of_property_read_u32(np, "height-mm", &mm))
		mode->height_mm = mm;
	drm_mode_set_name(mode);
}

/*
 * UI animation on this SoC is limited by DRAM bandwidth, not by the GPU or CPU
 * clock: Samsung keeps a 1.352 GHz floor on the MIF domain while the 1080p
 * panel scans out and asks for 1.79-2.0 GHz at the top GPU OPPs. Mainline has
 * no MIF consumer at all, so the domain stays wherever S-Boot left it. This
 * pins it when the DT asks for it; the ACPM clock provider is only registered
 * after the fvp firmware loads from the rootfs, so retry for a minute.
 */
static void decon_mif_floor(struct work_struct *work)
{
	struct decon7885 *decon =
		container_of(work, struct decon7885, mif_work.work);
	struct device *dev = decon->drm.dev;
	struct clk *mif;
	int ret;

	mif = devm_clk_get_optional(dev, "mif");
	if (IS_ERR(mif)) {
		if (PTR_ERR(mif) == -EPROBE_DEFER && ++decon->mif_retries < 60) {
			schedule_delayed_work(&decon->mif_work, HZ);
			return;
		}
		dev_warn(dev, "MIF clock unavailable: %pe\n", mif);
		return;
	}
	if (!mif)
		return;

	ret = clk_set_rate(mif, decon->mif_rate);
	if (ret)
		dev_warn(dev, "cannot set MIF to %lu Hz: %d\n",
			 decon->mif_rate, ret);
	else
		dev_info(dev, "MIF floor: %lu Hz\n", decon->mif_rate);
}

static int decon_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct decon7885 *decon;
	struct drm_device *drm;
	struct device_node *fb_np;
	struct resource fb_res;
	const u64 *modifiers = NULL;
	u64 afbc_mods[3];
	const u32 *formats = decon_formats;
	unsigned int num_formats = ARRAY_SIZE(decon_formats);
	void *fb;
	u32 size, afbc_variant = 0, scanout_format = 0, mif_freq;
	int irq, ret;

	decon = devm_drm_dev_alloc(dev, &decon_driver, struct decon7885, drm);
	if (IS_ERR(decon))
		return PTR_ERR(decon);
	drm = &decon->drm;

	decon->regs = devm_platform_ioremap_resource_byname(pdev, "decon");
	if (IS_ERR(decon->regs))
		return PTR_ERR(decon->regs);
	decon->idma = devm_platform_ioremap_resource_byname(pdev, "idma");
	if (IS_ERR(decon->idma))
		return PTR_ERR(decon->idma);

	/*
	 * jackpotlte: S-Boot configures DECON0/DSIM but leaves the output
	 * stopped; the panel keeps its own GRAM image until scanout starts.
	 */
	writel(HW_SW_TRIG_CONTROL_START, decon->regs + HW_SW_TRIG_CONTROL);
	udelay(100);

	if (!(readl(decon->regs + GLOBAL_CONTROL) & GLOBAL_CONTROL_RUN_STATUS))
		return dev_err_probe(dev, -ENODEV, "DECON is not running\n");
	size = readl(decon->idma + IDMA_SRC_SIZE);
	if (!IDMA_SRC_SIZE_W(size) || !IDMA_SRC_SIZE_H(size))
		return dev_err_probe(dev, -ENODEV, "no scanout size: %#x\n", size);
	decon_init_mode(decon, IDMA_SRC_SIZE_W(size), IDMA_SRC_SIZE_H(size));

	fb_np = of_parse_phandle(dev->of_node, "memory-region", 0);
	if (!fb_np)
		return dev_err_probe(dev, -EINVAL, "no memory-region\n");
	ret = of_address_to_resource(fb_np, 0, &fb_res);
	of_node_put(fb_np);
	if (ret)
		return ret;
	decon->boot_fb = fb_res.start;

	decon->backlight = devm_of_find_backlight(dev);
	if (IS_ERR(decon->backlight))
		return PTR_ERR(decon->backlight);

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	/* take the screen over from simplefb, then blank the old buffer */
	ret = aperture_remove_conflicting_devices(fb_res.start,
						  resource_size(&fb_res),
						  decon_driver.name);
	if (ret)
		return ret;
	fb = memremap(fb_res.start, resource_size(&fb_res), MEMREMAP_WC);
	if (!fb)
		return -ENOMEM;
	memset(fb, 0, resource_size(&fb_res));
	memunmap(fb);

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;
	/* a rotated desktop needs framebuffers of the transposed size */
	drm->mode_config.max_width = max(decon->mode.hdisplay, decon->mode.vdisplay);
	drm->mode_config.max_height = drm->mode_config.max_width;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &decon_mode_config_funcs;

	ret = drmm_connector_init(drm, &decon->connector, &decon_connector_funcs,
				  DRM_MODE_CONNECTOR_DSI, NULL);
	if (ret)
		return ret;
	drm_connector_helper_add(&decon->connector, &decon_connector_helper_funcs);

	/*
	 * The plane exposes one format: RGB565 halves the scanout read
	 * bandwidth, XRGB8888 is the bootloader's untouched default.
	 */
	if (!of_property_read_u32(dev->of_node, "samsung,scanout-format",
				  &scanout_format) && scanout_format == 565) {
		formats = decon_formats_565;
		num_formats = ARRAY_SIZE(decon_formats_565);
		dev_info(dev, "RGB565 scanout (IDMA format %u)\n",
			 IDMA_IMG_FORMAT_RGB565);
	}

	of_property_read_u32(dev->of_node, "samsung,afbc-variant", &afbc_variant);
	decon->afbc_modifier = decon_afbc_modifier(afbc_variant);
	if (decon->afbc_modifier != DRM_FORMAT_MOD_LINEAR) {
		afbc_mods[0] = decon->afbc_modifier;
		afbc_mods[1] = DRM_FORMAT_MOD_LINEAR;
		afbc_mods[2] = DRM_FORMAT_MOD_INVALID;
		modifiers = afbc_mods;
		dev_info(dev, "AFBC scanout: modifier 0x%016llx\n",
			 decon->afbc_modifier);
	}

	/*
	 * "samsung,mif-freq" (Hz) is off by default. It pins the memory bus;
	 * the display must still come up if the ACPM clock is not there yet,
	 * so the work is scheduled rather than looked up here.
	 */
	if (!of_property_read_u32(dev->of_node, "samsung,mif-freq",
				  &mif_freq) && mif_freq) {
		decon->mif_rate = mif_freq;
		INIT_DELAYED_WORK(&decon->mif_work, decon_mif_floor);
		schedule_delayed_work(&decon->mif_work, 0);
	}

	ret = drm_simple_display_pipe_init(drm, &decon->pipe, &decon_pipe_funcs,
					   formats, num_formats,
					   modifiers, &decon->connector);
	if (ret)
		return ret;

	ret = drm_vblank_init(drm, 1);
	if (ret)
		return ret;
	drm_mode_config_reset(drm);

	irq = platform_get_irq_byname(pdev, "frame-start");
	if (irq < 0)
		return irq;
	writel(FRAME_START_INT_PEND, decon->regs + INTERRUPT_PENDING);
	writel(readl(decon->regs + INTERRUPT_ENABLE) | INT_EN | FRAME_START_INT_EN,
	       decon->regs + INTERRUPT_ENABLE);
	ret = devm_request_irq(dev, irq, decon_frame_start_irq, 0,
			       dev_name(dev), decon);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, drm);
	ret = drm_dev_register(drm, 0);
	if (ret)
		return ret;

	drm_client_setup(drm, NULL);
	return 0;
}

static void decon_remove(struct platform_device *pdev)
{
	struct drm_device *drm = platform_get_drvdata(pdev);
	struct decon7885 *decon = to_decon(drm);

	if (decon->mif_rate)
		cancel_delayed_work_sync(&decon->mif_work);

	drm_dev_unplug(drm);
	drm_atomic_helper_shutdown(drm);
}

static void decon_shutdown(struct platform_device *pdev)
{
	drm_atomic_helper_shutdown(platform_get_drvdata(pdev));
}

static const struct of_device_id decon_of_match[] = {
	{ .compatible = "samsung,exynos7885-decon" },
	{ }
};
MODULE_DEVICE_TABLE(of, decon_of_match);

static struct platform_driver decon_platform_driver = {
	.driver = {
		.name = "exynos7885-decon",
		.of_match_table = decon_of_match,
	},
	.probe = decon_probe,
	.remove = decon_remove,
	.shutdown = decon_shutdown,
};
module_platform_driver(decon_platform_driver);

MODULE_DESCRIPTION("Exynos 7885 DECON KMS on the bootloader's display setup");
MODULE_LICENSE("GPL");
