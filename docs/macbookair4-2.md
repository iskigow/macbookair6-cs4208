# MacBookAir4,2: how the headset support works

On the MacBookAir4,2 (13", Mid 2011) the driver supports the headset mic and
buttons, plain headphones and system sleep. Install it as described in the main
README; nothing else is needed.

Known limits:

- It was tested on one MacBookAir4,2, with three headsets: Apple EarPods, a
  non-Apple headset with one button, and plain headphones. The kernels were
  Ubuntu's 7.0.0-48 and, with the EarPods only, 7.0.0-56.
- With a poor contact in the jack the mic may not be found until the plug is
  re-seated. Plugging in and out a few times can clean a jack that was not used
  for long.
- The code that drives the "Mikey" chip may move to a driver of its own (#44).
  That should not change how it is used.

## What the driver does

- When the headphone jack is plugged, the driver identifies the headset on the
  Mikey chip (about 1 s, retried up to three times) and, if it has a mic,
  records from it on both channels. Plain (3-pole) headphones are recognised at
  the first try (about 1.3 s) and keep the internal mic.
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

## The hardware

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
  and turns on the mic bias (LDO). The stock Linux driver does not know these
  chips, so with it the headset mic stays unpowered.

The driver runs that sequence. With Apple EarPods it ends with the same
headset identification macOS reports (`IPHS_ID` 0x1724: registers
0x0A = 0x47, 0x0B = 0x93), the mic reported present (0x0C bit 1) and the CD3282
in mode 3 (headset with remote).

The delays mostly follow macOS; the wait after the chip is enabled is shorter
(300 ms instead of 700 ms). Keeping the HDA codec awake and an extra reset cycle
turned out not to matter (it also works with the codec suspended). With a poor
contact of the jack the chip reads 0x0E = 0xD0 and 0x0B = 0x03, and every try
fails until the plug is re-seated.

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

## History

This was first done from user space, by a Python script that ran the same
sequence over the SMBus. The driver replaced it, and both must not drive the chip
at the same time, so the script was removed. It is still in the git history:
[`experimental/macbookair4-2/mikey-headset.py`](https://github.com/iskigow/macbookair6-cs4208/blob/470c7ff/experimental/macbookair4-2/mikey-headset.py).

How the Mikey chip access should fit in the kernel is discussed in #44. This work
was done with the assistance of an AI tool, see [ai-disclosure.md](ai-disclosure.md).
