# macbookair6-cs420x

> **Name change.** This project was called *macbookair6-cs4208*. It is now
> *macbookair6-cs420x* because it also supports the CS4206 codec of the
> MacBookAir4,2. The repository, its URL and the DKMS package keep the name
> `macbookair6-cs4208`, so the commands below are unchanged.

Linux support work for the Cirrus Logic CS420x audio codecs in MacBook Airs:
the CS4208 in the MacBookAir6,1 / MacBookAir6,2 (Mid 2013 and Early 2014) and
the MacBookAir7,2 (13-inch, Early 2015), and the CS4206 in the
MacBookAir4,2 (Mid 2011). It started with the **headset microphone on the
combo jack**, which has never worked on Linux
([Launchpad bug 1410618](https://bugs.launchpad.net/ubuntu/+source/alsa-driver/+bug/1410618)).

**Purpose:** mature this fix in public before proposing it to the Linux
kernel. Owners of these machines install it, test it, report results with
evidence and help improve it. When it is ready, the history of this
repository becomes the patch series sent to the ALSA maintainers.

## Status

Experimental. The fix works on the maintainer's MacBookAir6,1 and
MacBookAir4,2 and is being merged here as a series of reviewed pull
requests, one per future kernel patch. Releases are listed under
[Releases](https://github.com/iskigow/macbookair6-cs4208/releases); the
commands below install the latest one.

With the fix:

- the headset mic of a 4-pole (CTIA) headset works;
- plugging a headset selects its mic; plugging 3-pole headphones or
  unplugging switches back to the internal mic;
- jack state stays stable across codec suspend/resume;
- the headset buttons work: play/pause on any CTIA headset with a
  button, and volume up/down on headsets that send them (tested with an
  Apple headset), reported as media keys.

On the **MacBookAir4,2**, where the headset is handled by an Apple "Mikey"
chip next to the codec (see [docs/macbookair4-2.md](docs/macbookair4-2.md)):

- the headset mic works (Apple EarPods and a non-Apple headset tested), and
  plain headphones keep the internal mic;
- the headset buttons work: play/pause, and volume up/down on Apple headsets;
- it keeps working across unplug/replug and system sleep;
- the internal mic now records on both channels.

## Tested

| Machine | Kernel | Arch | Result | Reports |
|---|---|---|---|---|
| MacBookAir6,1 (board Mac-35C1E88140C3E6CF) | Ubuntu 7.0.0-44-generic and 7.0.0-48-generic (full test protocol); 7.0.0-56-generic (mic, buttons, system sleep); 7.0.0-57/58/59/60-generic and 7.3.0-23/24/27-generic (automatic sound test only, see below); 7.3.0-25-generic (same sources, software tests only); 7.0.0-43-generic (same sources, module machine code verified); 7.0.0-45/46-generic (same sources, not booted) | x86_64 | works | [#16](https://github.com/iskigow/macbookair6-cs4208/issues/16) |
| MacBookAir6,2 | — | — | untested | help wanted: [#7](https://github.com/iskigow/macbookair6-cs4208/issues/7) |
| MacBookAir7,1 (11-inch, Early 2015) | — | — | untested | help wanted: [#14](https://github.com/iskigow/macbookair6-cs4208/issues/14) |
| MacBookAir7,2 (13-inch, Early 2015) | Kubuntu 7.0.0-56-generic | x86_64 | works: tested by a contributor, not by the maintainer (headset mic, buttons, plugging and unplugging, also during system sleep) | [#59](https://github.com/iskigow/macbookair6-cs4208/pull/59), [#14](https://github.com/iskigow/macbookair6-cs4208/issues/14) |
| MacBookAir4,2 | Ubuntu 7.0.0-48-generic and 7.0.0-56-generic | x86_64 | works | [#39](https://github.com/iskigow/macbookair6-cs4208/issues/39) |

All test reports, open and closed, are listed under the
[`hardware-test`](https://github.com/iskigow/macbookair6-cs4208/issues?q=label%3Ahardware-test)
label.

The code is architecture-independent and only changes behaviour on codecs
with subsystem ID 106b:7100 or 106b:7200 (MacBookAir6,x), 106b:7d00
or 106b:7e00 (MacBookAir7,x) or 106b:5b00 (MacBookAir4,2); every other machine
using this driver keeps the stock behaviour. The only addition is the fix for
the iMac 16,1 from newer kernels, so that installing this driver on them does
not lose it.

### Supported kernels

The module is built against internal ALSA HDA headers that are not a
stable kernel API, and they differ between distributions (Ubuntu's 7.0
kernels change the layout of a structure this driver allocates). So that
nobody ends up with corrupted memory or silent audio, DKMS only builds the
module for kernels that were verified to match:

- Ubuntu 26.04: `7.0.0-43-generic`, `7.0.0-44-generic`, `7.0.0-45-generic`,
  `7.0.0-46-generic`, `7.0.0-48-generic`, `7.0.0-56-generic`,
  `7.0.0-57-generic`, `7.0.0-58-generic`, `7.0.0-59-generic`,
  `7.0.0-60-generic`.
- Ubuntu 26.10: `7.3.0-23-generic`, `7.3.0-24-generic`,
  `7.3.0-25-generic`, `7.3.0-27-generic`.

`7.0.0-57-generic` to `7.0.0-60-generic`, and `7.3.0-23-generic`, `-24`
and `-27`, passed a basic automatic test only: a virtual machine running
each kernel was given the real sound card of a MacBookAir6,1, and the
driver found the headset mic and recorded a test tone through the headset
mic and the internal mic. `7.3.0-25-generic` has the same sources and
passed the software part of that test, without the sound card. Plugging and unplugging, the buttons and system sleep were not
tested on any of these kernels, and neither was the MacBookAir4,2. If
something fails there, please open an issue.

New kernels are tested differently on each machine:

- **MacBookAir6,x:** each new kernel gets the automatic test above before
  it is added to the list. A version between two tested ones, with the same
  sources, may be added after the software part only. The full protocol is repeated, in part or
  completely, when someone reports a problem.
- **MacBookAir4,2:** new kernels are tested **on demand**, when the
  maintainer's machine is in use or when someone sends a report. Its
  headset mic depends on a second chip, outside the sound card, and on
  Apple's firmware, so a virtual machine cannot test it: each kernel has
  to be booted on the machine. DKMS still builds the driver there for
  every kernel in the list, tested on that machine or not; the table
  above says which ones were.

Test reports and suggestions to improve the automatic test are welcome,
above all a way to cover the MacBookAir4,2: use
[#8](https://github.com/iskigow/macbookair6-cs4208/issues/8) or see
[docs/testing.md](docs/testing.md).

On any other kernel DKMS skips the build and the stock driver keeps
working (without the headset mic). This includes routine kernel
updates: after Ubuntu installs a kernel that is not listed, the headset
mic stops working on that kernel until a release adds it. Check the
[releases](https://github.com/iskigow/macbookair6-cs4208/releases) and
[#8](https://github.com/iskigow/macbookair6-cs4208/issues/8), or keep
booting a supported kernel from the boot menu.

Mainline 7.0.14 passed the same automatic test, but DKMS does not build
for mainline kernels. Support for other kernels is tracked in
the issues; see [CONTRIBUTING.md](CONTRIBUTING.md#adding-a-kernel) to
help.

## Install

Requirements: `dkms`, `git` and the headers of your running kernel
(`linux-headers-$(uname -r)` on Ubuntu).

With Secure Boot enabled (`mokutil --sb-state`), the module is signed
with the DKMS key, which must be enrolled or the module will not load.
On Ubuntu, check with
`mokutil --test-key /var/lib/shim-signed/mok/MOK.der`; if it is not
enrolled, run `sudo update-secureboot-policy --enroll-key`, reboot and
complete the enrollment in the blue MokManager screen.

```sh
git clone https://github.com/iskigow/macbookair6-cs4208.git
cd macbookair6-cs4208
VER=$(git describe --tags --abbrev=0 | sed 's/^v//')   # latest release
git archive --prefix=macbookair6-cs4208-$VER/ v$VER | sudo tar -x -C /usr/src
sudo dkms install macbookair6-cs4208/$VER
sudo reboot
```

DKMS keeps a copy of the original module and rebuilds this one when a
supported kernel is installed later. `dkms install` only builds for the
running kernel: if another supported kernel is already installed, build
for it too (`ls /lib/modules` lists the installed kernels):

```sh
sudo dkms install macbookair6-cs4208/$VER -k <kernel release>
```

### Optional: keep the HDA controller awake

By default Linux runtime-suspends the whole HDA controller when audio is
idle, and plug events are lost while it sleeps: if you plug a headset
into an idle machine, the next sound starts on the speakers and then
moves to the headset. Keeping the controller awake fixes this; the codec
itself still powers down when idle (measured: off 28.3 s out of 30 s).
The cost is a slightly higher idle power use of the controller (not
measured), and the setting also applies to the HDMI audio controller.

```sh
sudo install -m 644 modprobe.d/macbookair-audio.conf /etc/modprobe.d/
sudo reboot
```

Details in [docs/findings.md](docs/findings.md#5-keep-the-hda-controller-awake).

### Upgrade

Remove the installed version first, then install the new one with the
`VER=…`, `git archive` and `dkms install` lines above:

```sh
cd macbookair6-cs4208
git pull --ff-only                 # brings the new release tag
OLD=$(dkms status -m macbookair6-cs4208 | sed -n 's|^macbookair6-cs4208/\([^,]*\),.*|\1|p' | head -n1)
sudo dkms remove macbookair6-cs4208/$OLD --all
sudo rm -r /usr/src/macbookair6-cs4208-$OLD
```

### Testing unreleased code (development builds)

To test a fix before it is released (the current `main` or an open pull
request), build it straight from source with `scripts/install-dev.sh`.
This is **not a release**:

> Installing a development build is entirely at your own risk. Make sure
> you understand what it contains. Pull requests from third parties and
> modified forks are not reviewed by the maintainer, who cannot guarantee
> their safety and cannot be held liable for any damage they cause.

Building a pull request runs its code as root and inside the kernel: only
install pull requests of this repository that you were asked to test, and
read the diff first. The script waits until you have read the warning,
then lists the commits and changed files (for `main`, since the last
release; for a pull request, against `main`), offers the full diff, and
installs only after you type `yes`.

Remove any installed version first (see [Upgrade](#upgrade)), then, from
an up-to-date clone:

```sh
scripts/install-dev.sh pr <N>      # pull request <N>
scripts/install-dev.sh main        # or the current main branch
sudo reboot
```

The build is installed as `<version>-dev.g<commit>`, so `dkms status` and
the evidence report show that it is a development build; say so, with
that version, when you report. To go back to a release:

```sh
scripts/install-dev.sh --remove
```

then install the release with the commands in [Install](#install).

## Uninstall

```sh
OLD=$(dkms status -m macbookair6-cs4208 | sed -n 's|^macbookair6-cs4208/\([^,]*\),.*|\1|p' | head -n1)
sudo dkms remove macbookair6-cs4208/$OLD --all
sudo rm -r /usr/src/macbookair6-cs4208-$OLD
sudo rm -f /etc/modprobe.d/macbookair-audio.conf   # if you installed it
sudo reboot
```

`dkms remove` restores the original module.

## Test and report

Follow [docs/testing.md](docs/testing.md), then open a *Hardware test
report* issue with the file produced by `scripts/collect-evidence.sh`.
The script collects no personal data (no user or host names, serial
numbers or network addresses). Reports from MacBookAir6,2 owners are
especially welcome, as are reports of things that do not work.

### Something that used to work stopped working

Open a *Bug report* issue. What helps most is one evidence report from
the version that fails and one from the version that worked:

1. On the version that fails, run `scripts/collect-evidence.sh --debug-on`,
   repeat what fails, then run `scripts/collect-evidence.sh`.
2. Find out what changed. If you updated the kernel, boot the previous
   one from the boot menu. If you updated this driver, remove it (see
   [Uninstall](#uninstall)) and install the version that worked: the
   commands of [Install](#install) with, for example, `VER=0.1.5`.
3. Repeat step 1 there. Change only one thing at a time, the kernel or
   the driver.
4. Attach both files and say which one works. Read them first and remove
   anything you do not want to share.

If you cannot go back to the version that worked, send the report from
the one that fails: it is already useful.

## How it works

[docs/findings.md](docs/findings.md) explains the hardware, what the
macOS driver does, what was missing on Linux and why each part of the
fix is there. For the MacBookAir4,2, see
[docs/macbookair4-2.md](docs/macbookair4-2.md).

## Reverse engineering statement

The required codec settings were found by studying how the macOS 11.6
AppleHDA driver behaves on these machines (its symbols, disassembly and
layout data), and for the MacBookAir4,2 also the macOS 10.13.6 AppleHDA and
AppleMikeyDriver, for interoperability, and by experiment on the hardware.
Only behaviour is described here. This repository contains no Apple code
and no Apple files.

## AI assistance

This work was done with the help of an AI coding assistant (Claude Code,
model Claude Opus 5.5): reverse engineering, driver code, tests and
documentation. Every change is reviewed and tested on real hardware by
the maintainer, who signs off on it and is responsible for it. Each
commit message ends with a line stating the assistance, and pull
requests say what the tool did, following the kernel's
`Documentation/process/generated-content.rst` and
`coding-assistants.rst`. Details:
[docs/ai-disclosure.md](docs/ai-disclosure.md).

## Repository layout

```
src/        kernel files at their upstream paths (pristine v7.0 + fixes)
packaging/  out-of-tree build and per-kernel internal-header sets
dkms.conf   DKMS package definition
modprobe.d/ optional setting that keeps the HDA controller awake
scripts/    collect-evidence.sh (test reports), check-publish.sh
tests/      tests for the packaging and scripts
docs/       findings, testing protocol, AI disclosure
```

## License

GPL-2.0 ([LICENSE](LICENSE)). Files imported from the kernel keep their
SPDX headers; files written for this repository are GPL-2.0-only.

Contributions are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) and
the [code of conduct](CODE_OF_CONDUCT.md).
