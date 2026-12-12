// SPDX-License-Identifier: GPL-2.0
/*
 * Sound card of the Samsung Galaxy A8 (2018), SM-A530F.
 *
 * Everything goes through the ABOX DSP. Front ends (the PCM devices): RDMA0
 * playback (hw:0,0) and, when the codec is described, WDMA1 capture (hw:0,1).
 * Back ends: UAIF3 to the TFA9872 speaker amplifier and UAIF0 to the COD3035X
 * codec (headphones, built-in and headset microphones). ABOX is the I2S clock
 * provider on both. The ABOX mixer routes (SPUS OUT0 -> SIFS1 -> UAIF SPK3
 * for the speaker, UAIF0 -> NSRC0 -> WDMA1 for capture) are set from
 * userspace with its ALSA controls.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/samsung/abox.h>
#include <sound/soc.h>

static const struct snd_soc_dapm_widget jackpotlte_widgets[] = {
	SND_SOC_DAPM_SPK("Speaker", NULL),
	SND_SOC_DAPM_HP("Headphone", NULL),
	SND_SOC_DAPM_MIC("Built-in Mic", NULL),
	SND_SOC_DAPM_MIC("Sub Mic", NULL),
	SND_SOC_DAPM_MIC("Headset Mic", NULL),
};

static const struct snd_soc_dapm_route jackpotlte_routes[] = {
	{ "Speaker", NULL, "Spk OUT" },

	{ "Headphone", NULL, "HPOUTLN" },

	/*
	 * The A8 microphones are digital: DMIC1/DMIC2 on IN1L/IN2L carry no
	 * codec bias (downstream mic-bias-mode is <0 0 2 0>).  Only the
	 * headset microphone on MIC3 is analog and uses MICBIAS2.
	 */
	{ "IN1L", NULL, "Built-in Mic" },
	{ "IN2L", NULL, "Sub Mic" },
	{ "IN3L", NULL, "Headset Mic" },
	{ "MIC3_PGA", NULL, "MICBIAS2" },
};

/* a DPCM front end: an ABOX DMA DAI with its DMA platform */
static int jackpotlte_front_end(struct device *dev, struct snd_soc_dai_link *link,
				const char *name, struct device_node *platform_np,
				bool capture)
{
	struct snd_soc_dai_link_component *cpu, *platform;

	cpu = devm_kzalloc(dev, sizeof(*cpu), GFP_KERNEL);
	platform = devm_kzalloc(dev, sizeof(*platform), GFP_KERNEL);
	if (!cpu || !platform)
		return -ENOMEM;
	cpu->dai_name = name;
	platform->of_node = platform_np;

	link->name = name;
	link->stream_name = name;
	link->cpus = cpu;
	link->num_cpus = 1;
	link->codecs = &snd_soc_dummy_dlc;
	link->num_codecs = 1;
	link->platforms = platform;
	link->num_platforms = 1;
	link->dynamic = 1;
	link->ignore_suspend = 1;
	if (capture) {
		link->capture_only = 1;
		link->trigger[SNDRV_PCM_STREAM_CAPTURE] = SND_SOC_DPCM_TRIGGER_POST;
	} else {
		link->playback_only = 1;
		link->trigger[SNDRV_PCM_STREAM_PLAYBACK] = SND_SOC_DPCM_TRIGGER_POST;
	}
	return 0;
}

/* a DPCM back end: an ABOX UAIF, I2S with ABOX as clock provider */
static int jackpotlte_back_end(struct device *dev, struct snd_soc_dai_link *link,
			       const char *name, struct snd_soc_dai_link_component *codecs,
			       int num_codecs)
{
	struct snd_soc_dai_link_component *cpu;

	cpu = devm_kzalloc(dev, sizeof(*cpu), GFP_KERNEL);
	if (!cpu)
		return -ENOMEM;
	cpu->dai_name = name;

	link->name = name;
	link->stream_name = name;
	link->cpus = cpu;
	link->num_cpus = 1;
	link->codecs = codecs;
	link->num_codecs = num_codecs;
	link->no_pcm = 1;
	/*
	 * Do not ignore system suspend: the amp/codec have to power down with
	 * the DSP.  With ignore_suspend the TFA stays enabled while the ABOX
	 * stops its I2S clocks, and it buzzes on the next resume (s2idle).
	 */
	link->ignore_pmdown_time = 1;
	link->dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			SND_SOC_DAIFMT_CBC_CFC;
	link->be_hw_params_fixup = abox_hw_params_fixup_helper;
	return 0;
}

static int jackpotlte_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct device_node *rdma, *wdma, *codec_np;
	struct snd_soc_dai_link_component *amps, *codec;
	struct snd_soc_dai_link *links;
	struct snd_soc_card *card;
	int i, n_amps, n_links = 0, ret;

	card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	links = devm_kcalloc(dev, 4, sizeof(*links), GFP_KERNEL);
	if (!card || !links)
		return -ENOMEM;

	n_amps = of_count_phandle_with_args(np, "samsung,speaker-amps", NULL);
	if (n_amps <= 0)
		return dev_err_probe(dev, -EINVAL, "no samsung,speaker-amps\n");
	amps = devm_kcalloc(dev, n_amps, sizeof(*amps), GFP_KERNEL);
	if (!amps)
		return -ENOMEM;
	for (i = 0; i < n_amps; i++) {
		amps[i].of_node = of_parse_phandle(np, "samsung,speaker-amps", i);
		amps[i].dai_name = "tfa98xx-hifi";
	}

	rdma = of_parse_phandle(np, "samsung,abox-rdma", 0);
	if (!rdma)
		return dev_err_probe(dev, -EINVAL, "no samsung,abox-rdma\n");

	codec_np = of_parse_phandle(np, "samsung,codec", 0);
	if (codec_np) {
		wdma = of_parse_phandle(np, "samsung,abox-wdma", 0);
		if (!wdma)
			return dev_err_probe(dev, -EINVAL, "no samsung,abox-wdma\n");

		codec = devm_kzalloc(dev, sizeof(*codec), GFP_KERNEL);
		if (!codec)
			return -ENOMEM;
		codec->of_node = codec_np;
		codec->dai_name = "cod3035x-aif";
	}

	/* front ends first: their link index is the PCM device number */
	ret = jackpotlte_front_end(dev, &links[n_links++], "RDMA0", rdma, false);
	if (ret)
		return ret;
	if (codec_np) {
		ret = jackpotlte_front_end(dev, &links[n_links++], "WDMA1", wdma,
					   true);
		if (ret)
			return ret;
	}

	ret = jackpotlte_back_end(dev, &links[n_links], "UAIF3", amps, n_amps);
	if (ret)
		return ret;
	/* the amplifier only plays */
	links[n_links++].playback_only = 1;

	/* capture needs the codec; without it the card is playback only */
	if (codec_np) {
		ret = jackpotlte_back_end(dev, &links[n_links++], "UAIF0", codec, 1);
		if (ret)
			return ret;
	}

	card->dev = dev;
	card->owner = THIS_MODULE;
	card->name = "SM-A530F";
	card->dai_link = links;
	card->num_links = n_links;
	card->dapm_widgets = jackpotlte_widgets;
	card->num_dapm_widgets = ARRAY_SIZE(jackpotlte_widgets);
	card->dapm_routes = jackpotlte_routes;
	card->num_dapm_routes = ARRAY_SIZE(jackpotlte_routes);

	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id jackpotlte_of_match[] = {
	{ .compatible = "samsung,jackpotlte-sound" },
	{ }
};
MODULE_DEVICE_TABLE(of, jackpotlte_of_match);

static struct platform_driver jackpotlte_driver = {
	.probe = jackpotlte_probe,
	.driver = {
		.name = "jackpotlte-sound",
		.of_match_table = jackpotlte_of_match,
		.pm = &snd_soc_pm_ops,
	},
};
module_platform_driver(jackpotlte_driver);

MODULE_DESCRIPTION("Samsung Galaxy A8 (2018) sound card");
MODULE_LICENSE("GPL");
