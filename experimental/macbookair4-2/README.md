# MacBookAir4,2 headset mic — experimental prototype

**Status: experimental, development only.** See issue #39.

The driver now runs this sequence itself (pull request #40): install the
development build with `scripts/install-dev.sh pr 40` and plug a headset. The
script below is kept to reproduce the sequence by hand. Tested with room music,
voice, the plug/unplug cycle, the headset buttons and system sleep with a headset
plugged.

## The driver version

- When the headphone jack is plugged, the driver identifies the headset on the
  Mikey chip (about 1 s, retried up to three times) and, if it has a mic,
  records from it on both channels. With a poor contact of the jack every try
  can fail: re-seat the plug. Plain (3-pole) headphones are recognised at the
  first try (about 1.3 s) and keep the internal mic.
- The internal mic is named "Internal Mic". The headset mic is reported on a
  "Mic" jack, so PipeWire switches to it automatically and shows the internal mic
  as unavailable while the headset is plugged.
- `options snd_hda_codec_cs420x headset_jack=1` (in `/etc/modprobe.d/`) reports
  it as a "Headset Mic" instead: desktops ask at each plug whether a headset was
  plugged, and both inputs stay selectable. Which one should be the default is
  discussed in #42.
- The headset buttons work: the CD3282 reports them in its register 0x0d and
  through the H1 GPE of MKY0 (0x15), and the driver reports play/pause, volume
  up and volume down on the headphone jack input, as on the MacBookAir6,x. Each
  press is one key click; reporting holds is #43.
- While the headset mic is selected, the driver sets the pin's boost to +30 dB,
  as macOS does (`Boost` 3 for both mics in its pin map for this Mac).
- `sudo dmesg | grep -i "headset mic"` shows each identification; for details,
  `echo 'module snd_hda_codec_cs420x +p' | sudo tee /sys/kernel/debug/dynamic_debug/control`.

## What it does

On the MacBookAir4,2 (13", Mid 2011, Cirrus Logic CS4206, layout-id 91) the
headset mic is not handled by the codec alone:

- **Codec:** the headset mic arrives on pin 0x0d (the internal mic's pin) as the
  **left** channel of ADC 0x06; the right channel is the internal mic. macOS
  selects one of them with vendor coefficient 0x02 bits 12:11 (0x0800 headset,
  0x1000 internal). With Linux's default value (0x000a) both channels are
  captured in stereo.
- **Mic bias and detection:** a TI CD3282 "Mikey" chip at SMBus address 0x39
  (ACPI `\_SB_.PCI0.SBUS.BUS0.MKY0`, reset line `H1EN` = PCH GPIO16) and a
  TI TS3A8235 jack switch at 0x3B. macOS keeps the CD3282 in reset until a
  headset is plugged, probes the plug orientation, then identifies the headset
  and turns on the mic bias (LDO). Linux has no driver for these chips, so the
  headset mic stays unpowered.

`mikey-headset.py` runs that sequence. With Apple EarPods it ends with the same
headset identification macOS reports (`IPHS_ID` 0x1724: registers
0x0A = 0x47, 0x0B = 0x93), the mic reported present (0x0C bit 1) and the CD3282
in mode 3 (headset with remote).

The first success ran the whole sequence in one process with macOS's delays
(1/10/50/700 ms). Keeping the HDA codec awake and an extra reset cycle turned out
not to matter (it also works with the codec suspended). It is not proven that
the earlier failures came from stretched delays: they show the same readings as
the later failures caused by a poor contact of the jack (0x0E = 0xD0,
0x0B = 0x03), and a poor contact makes every try fail until the plug is
re-seated.

## Headset mic level and hiss

Measured with Apple EarPods and normal speech, at 100% input volume: speech at
about -30 dBFS, peaks around -10 dBFS (no clipping), and a hiss about 22-27 dB
below the speech. The hiss comes with the signal from the mic line: the
speech-to-hiss ratio is the same at every boost and input volume, and the
spectrum is broadband, with no tone to filter out. The input volume in the
sound settings only scales speech and hiss together (it sets the ADC gain
after the +30 dB boost); 70-100% gives a good speech level.

**The charger adds most of the noise.** The headset mic is sensitive to the
charger, through the ground shared by the 4-pole plug; changing the Mikey
chip's mode or mic bias made no difference. Measured with a third-party
MagSafe charger:
- **Ungrounded (2-pin plug):** mains hum (60 Hz, 180 Hz) and a series of tones
  at about 1.6-3.5 kHz from the charger's switching, audible without any gain.
- **Grounded (3-pin extension cord, earthed outlet):** the hum is gone. With the
  EarPods it was then as clean as on battery; with a non-Apple headset the
  switching tones remained.
- **On battery:** clean with both headsets. The EarPods keep their own faint
  broadband hiss (about 23 dB below speech) either way.

So use the 3-pin extension cord in an earthed outlet, or run on battery, for the
cleanest sound. An original Apple charger was not tried; it probably filters the
switching noise better than third-party ones.

macOS does not process the headset mic either: its layout applies noise
reduction, equalisation and gain stages to the internal mic only. Call apps
(Meet, Zoom, Discord...) suppress noise themselves. For a system-wide
noise-suppressed input, PipeWire's echo-cancel module with WebRTC noise
suppression lowered the hiss by about 16 dB in a test, with an audible
filtering of the voice. To use it, create
`~/.config/pipewire/pipewire.conf.d/60-noise-suppression.conf`:

```
context.modules = [
  { name = libpipewire-module-echo-cancel
    args = {
      library.name = aec/libspa-aec-webrtc
      aec.args = { webrtc.noise_suppression = true webrtc.high_pass_filter = true
                   webrtc.gain_control = false }
      source.props = { node.name = "noise_suppressed_source"
                       node.description = "Noise-suppressed mic" }
      sink.props = { node.name = "echo_cancel_sink" node.description = "Echo-cancel sink" }
      capture.props = { node.passive = true }
      playback.props = { node.passive = true }
    }
  }
]
```

then run `systemctl --user restart pipewire` and pick "Noise-suppressed mic" as
the input. Delete the file and restart PipeWire to undo it. EasyEffects with
its RNNoise filter is an alternative that may sound more natural.

## Trying the script

Only with the stock driver (not the development build), on a MacBookAir4,2, with a 4-pole headset plugged. This writes to devices on
the SMBus; the addresses and values are the ones macOS uses, but it is
experimental.

```sh
sudo apt install acpi-call-dkms           # firmware method calls (/proc/acpi/call)
sudo modprobe i2c-dev
sudo modprobe acpi_call
sudo ./mikey-headset.py
```

The script logs every step. A successful run shows `REMOTE: 0x0A=0x47 ...
0x0B=0x93` (values depend on the headset) and leaves the chip active. Then
record in stereo (`pw-record --channels 2 out.wav`): the left channel is the
headset mic, the right channel the internal mic. `sudo ./mikey-headset.py --off`
puts the chip back in reset; a reboot or power-off also does.

## Still to do

- Maybe a less noisy mic bias: the hiss could come from the CD3282's regulator
  (LDO level 3); changing it would also affect the remote detection.
- Decide how the Mikey chip access fits upstream (in the codec driver, or a
  separate driver for the MKY0 ACPI device).

This prototype was prepared with the assistance of Claude Code (Claude Opus 5.5),
which studied the macOS driver behaviour and wrote the script; it was run and
checked on the hardware by the maintainer. See docs/ai-disclosure.md.
