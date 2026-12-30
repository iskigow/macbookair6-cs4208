# Test protocol

Use this protocol to check the fix on your machine and to produce a
report that can be compared with others. It takes about 15 minutes.

You need: a 4-pole (CTIA) headset with mic, ideally also 3-pole
headphones (no mic), and the module installed (see the README).

Run all commands as your normal user, from the repository directory.
Commands needing root ask for `sudo`.

Keep GNOME Settings → Sound (and any other app with an input level
meter) closed during steps 4 and 5: its level meters keep the audio
device open, so the codec never goes idle and those steps test nothing.

## 0. Before you start

```sh
scripts/collect-evidence.sh
```

Check the report it writes (`evidence-<date>-<time>Z.txt`), section
`[module]`:

- `module:` is under `updates/dkms`;
- `loaded: yes`, and `loaded_srcversion` equals `file_srcversion`;
- the `dkms:` line shows `macbookair6-cs4208/<version>` as installed.

If it says `loaded: no`, shows a path under `kernel/`, or the two
srcversions differ, the stock driver is still running: check
`dkms status` and reboot.

Then turn on the driver's headset mic messages, so that the report can
show when the mic was detected or removed. They are debug messages, off
by default; this asks for `sudo` and lasts until the next reboot:

```sh
scripts/collect-evidence.sh --debug-on
```

## 1. Headset mic records voice

1. Plug the 4-pole headset.
2. Wait 2 seconds. In GNOME Settings → Sound, the input should switch to
   the headset microphone ("Microphone" / "Mic").
3. Run:

   ```sh
   scripts/collect-evidence.sh --record
   ```

   The script records 10 seconds from the default input. Do it in a quiet
   room (no fan, TV or music) with the input volume around 60 %: at 100 %
   the mic boost is at maximum and background noise gets close to the
   level of speech. Stay silent for the first 5 seconds, until "Speak
   now!", then speak continuously, in a normal voice, until it stops.

   The report shows the RMS level of the silent part (1–4.5 s) and of
   the voice part (6–10 s), and `rms_profile_0.5s` with the level of each half
   second. The first value is usually high: the mic path powers up with a
   short pop when the codec wakes. Speech should be clearly above the
   silence: 3–7× in the maintainer's tests.

## 2. 3-pole headphones

Unplug the headset and plug 3-pole headphones. Playback stays on the
headphones and the input switches back to the internal mic.

## 3. Unplug

Unplug everything. Playback moves to the speakers and the input stays
on the internal mic. Play a sound to check the speakers.

## 4. Idle and resume

1. Plug the headset and leave the machine idle for 30 seconds (no
   sound playing).
2. Play a short sound (for example press Backspace in an empty terminal).
3. Expected: the sound plays in the headset, GNOME shows no output or
   input change, and the input stays on the headset mic.

## 5. Plug while idle

This step depends on the optional setting that keeps the HDA controller
awake (README, "Optional: keep the HDA controller awake"). The evidence
report shows it as `power_save_controller: N`.

1. Unplug everything and leave the machine idle for 30 seconds.
2. Plug the headset, then play a sound.
3. Expected with the setting: the sound starts in the headset. Without
   it, the sound starts on the speakers and moves to the headset a
   moment later; that is a known limitation, report which one you saw.

## 6. Suspend and resume the machine

Use the normal system suspend (close the lid, or choose Suspend), wait
about 10 seconds, then wake the machine up. Check the result after each
of these:

1. Suspend with the headset plugged, resume: sound and input stay on the
   headset, without switching back and forth.
2. Suspend with the headset plugged, unplug it while suspended, resume:
   sound on the speakers, input on the internal mic.
3. Suspend with nothing plugged, plug the headset while suspended,
   resume: sound and input on the headset.

Before rebooting, save the log of steps 1–6 (the report only covers the
current boot):

```sh
scripts/collect-evidence.sh
```

## 7. Reboot with the headset plugged

Reboot with the headset plugged. After login, the input should be the
headset mic and output the headset, without switching back and forth.

The reboot turned the driver messages off again: run
`scripts/collect-evidence.sh --debug-on` once more before step 8. The
detection made during boot is not logged, but the report still shows the
jack states.

## 8. Report

Run the script once more with everything still plugged:

```sh
scripts/collect-evidence.sh --record
scripts/collect-evidence.sh --debug-off
```

In the report, `debug_messages:` says whether the driver messages were
logged. Open a *Hardware test report* issue, attach the `evidence-*.txt` files
and fill in the result of each step above. Read the files first: they
should contain no personal data, and you can edit anything you do not
want to share.

## 9. Headset buttons

The buttons are supported since v0.1.3. If you were asked to test a pull
request that changes them, install it as a development build
(README, "Testing unreleased code"), at your own risk:

```sh
scripts/install-dev.sh pr <N>
sudo reboot
scripts/collect-evidence.sh --debug-on
```

You need a headset with a mic and a play/pause button (one with volume
buttons too, if you have it) and, if possible, 3-pole headphones without
a mic. Open a music player and play something. Each press of a button
should do exactly one thing, at the moment you press it; holding a
button also counts as one press.

1. Plug the headset and wait 3 seconds. Press play/pause 5 times, about
   1 second apart: the music pauses and resumes 5 times.
2. Hold play/pause for 2 seconds, release, then press it once quickly:
   two actions in total.
3. If the headset has volume buttons: press volume up 5 times, then
   volume down 5 times. The volume moves one step per press, in the
   right direction.
4. Unplug and plug the headset 5 times, slowly and quickly: the music
   must not pause or resume by itself, and the volume must not change.
5. With 3-pole headphones: plug and unplug them 5 times. Nothing must
   pause or change.
6. With the headset plugged, run step 1 of this protocol (the mic must
   still record your voice).

Then collect the report and record the button keys (it asks for `sudo`
and needs `evtest`, `sudo apt install evtest`; press each button once
while it records):

```sh
scripts/collect-evidence.sh --buttons
scripts/collect-evidence.sh --debug-off
```

Report on the pull request, or with a *Hardware test report* issue
linking it: the headset model, which steps worked, and the evidence
file. Go back to a release afterwards with
`scripts/install-dev.sh --remove` (README).
