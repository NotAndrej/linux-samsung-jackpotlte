#!/bin/sh
# The ABOX muxes are not set by the kernel, and PulseAudio's generic card
# profile only has a headphones port, so route RDMA0 to the speaker and use a
# direct RDMA0 sink instead of the card profile.
set -u

i=0
while [ "$i" -lt 60 ]; do
	command -v pactl >/dev/null 2>&1 &&
		pactl info >/dev/null 2>&1 &&
		pactl list short cards 2>/dev/null | grep -q . && break
	i=$((i + 1)); sleep 0.5
done

amixer -c0 sset 'ABOX SPUS IN0' RDMA >/dev/null 2>&1
amixer -c0 sset 'ABOX SPUS OUT0' SIFS1 >/dev/null 2>&1
amixer -c0 sset 'ABOX SIFS1' 'SPUS OUT0' >/dev/null 2>&1
amixer -c0 sset 'ABOX UAIF SPK3' SIFS1 >/dev/null 2>&1

# Capture: NSRC0 powers up as RESERVED, which leaves WDMA1 without a back end
# (the PCM open fails with EINVAL). The built-in mic is DMIC1 on IN1L.
amixer -c0 sset 'ABOX NSRC0' 'UAIF0' >/dev/null 2>&1
amixer -c0 sset 'DMIC1 DMIC1 On' on >/dev/null 2>&1
amixer -c0 sset 'DMICL Mux1' 'DMIC1R DMIC1L' >/dev/null 2>&1
amixer -c0 sset 'DMICR Mux1' 'DMIC1R DMIC1R' >/dev/null 2>&1
amixer -c0 sset 'DMIC1' 7 >/dev/null 2>&1

command -v pactl >/dev/null 2>&1 || exit 0
pactl unload-module module-suspend-on-idle 2>/dev/null
pactl unload-module module-alsa-card 2>/dev/null
pactl load-module module-alsa-sink device=hw:0,0 sink_name=jackpotlte_speaker tsched=0 2>/dev/null
pactl set-default-sink jackpotlte_speaker 2>/dev/null
# the TFA is a mono speaker fed from the left slot: downmix so right-only
# content is not lost
pactl load-module module-remap-sink sink_name=mono master=jackpotlte_speaker \
	channels=1 channel_map=mono master_channel_map=front-left remix=yes 2>/dev/null
pactl set-default-sink mono 2>/dev/null
pactl load-module module-alsa-source device=hw:0,1 source_name=jackpotlte_mic tsched=0 2>/dev/null
pactl set-default-source jackpotlte_mic 2>/dev/null
