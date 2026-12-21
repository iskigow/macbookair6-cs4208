# MacBookAir4,2 headset mic — experimental prototype

**Status: experimental, development only.** Not part of the DKMS package and not
installed by it. Tested once, with room music as the sound source; the voice and
quality test and the headset buttons are still to be done. See issue #39.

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

What made it work, compared to earlier failed attempts: running the whole
sequence in one process with macOS's delays (1/10/50/700 ms), keeping the HDA
codec awake (as macOS only drives the chip while audio is powered), and
starting with a reset cycle of the chip.

## Trying it

Only on a MacBookAir4,2, with a 4-pole headset plugged. This writes to devices on
the SMBus; the addresses and values are the ones macOS uses, but it is
experimental.

```sh
sudo apt install acpi-call-dkms           # firmware method calls (/proc/acpi/call)
sudo modprobe i2c-dev
sudo modprobe acpi_call
# keep the codec awake while testing: no power saving, and play silence
echo 0 | sudo tee /sys/module/snd_hda_intel/parameters/power_save
python3 -c "import wave;w=wave.open('/tmp/silence.wav','wb');w.setnchannels(2);w.setsampwidth(2);w.setframerate(48000);w.writeframes(bytes(48000*4*60));w.close()"
pw-play /tmp/silence.wav &                # 60 s of silence to the headphones
sudo ./mikey-headset.py
```

The script logs every step. A successful run shows `REMOTE: 0x0A=0x47 ...
0x0B=0x93` (values depend on the headset) and leaves the chip active. Then
record in stereo (`pw-record --channels 2 out.wav`): the left channel is the
headset mic, the right channel the internal mic. `sudo ./mikey-headset.py --off`
puts the chip back in reset; a reboot or power-off also does.

## Still to do

- Voice and quality test of the headset mic.
- Headset buttons (play/pause, volume): reported by the CD3282 through the
  `_L15` GPE (`H1IL`) and register 0x0D.
- Run the sequence automatically on plug and resume, and expose the headset mic
  as its own input (a driver, or a service plus PipeWire/UCM configuration).
- Then decide how this fits with the codec patch for upstream.

This prototype was prepared with the assistance of Claude Code (Claude Opus 5.5),
which studied the macOS driver behaviour and wrote the script; it was run and
checked on the hardware by the maintainer. See docs/ai-disclosure.md.
