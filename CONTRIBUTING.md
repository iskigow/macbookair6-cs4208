# Contributing

Thanks for helping. This repository is meant to become a Linux kernel
patch series, so it follows the kernel's development process.

## Ways to help

- **Test on your hardware** and open a hardware test report (see
  [docs/testing.md](docs/testing.md)). MacBookAir6,2 reports are needed.
- **Pick an issue labelled `help wanted`**: other kernel versions, other
  CS4208 Macs, headset buttons.
- **Review pull requests**: kernel-style review comments are welcome.

## Pull requests

- **One logical change per pull request**, one commit each. Every commit
  should make sense as a kernel patch on its own.
- **Kernel commit style.** Subject `ALSA: hda/cirrus: cs420x: <imperative
  summary>`; the body explains the problem, the cause, the fix and how it
  was tested, wrapped at 72 columns. See the kernel's
  `Documentation/process/submitting-patches.rst`.
- **checkpatch:** run `scripts/checkpatch.pl --strict` from a kernel tree
  on the output of `git format-patch -1`: no errors or warnings.
- **Build:** `make -C packaging` must build for your kernel without
  warnings.
- **Hardware evidence:** driver changes need a test on a MacBook they affect;
  attach the output of `scripts/collect-evidence.sh` to the pull request.
  Others can test an open pull request with `scripts/install-dev.sh pr <N>`
  (a development build, at their own risk; see the README).
- **Signed commits, through a pull request:** changes reach `main` only
  through a pull request, and `main` only accepts commits with a verified
  GitHub signature (GPG, SSH or S/MIME). Force pushes and deleting `main`
  are refused.
- **How pull requests are merged:** a pull request that sits on top of
  the current `main` is merged by fast-forward; otherwise it is merged
  with a merge commit. Either way your signed commits land unchanged,
  with your own signature, and you are not asked to rebase.
  `git log --first-parent main` lists the merged pull requests. The
  maintainer creates merge commits locally and signs them
  (`git merge --no-ff -S --signoff`), rather than with GitHub's merge button,
  which authors them with the GitHub profile name instead of the
  repository identity.
- Before pushing, run the scripts in `tests/`. The pre-push hook
  (`ln -s ../../scripts/pre-push .git/hooks/pre-push`) runs
  `scripts/check-publish.sh` on every push.

## From this repository to the kernel

The patch series sent to the kernel is not the history of `main` as it
is: it is generated when it is sent, from the commits that change the
driver between two release tags, and applied to the ALSA tree
(`sound.git`). For example, this lists them in order, leaving out merge
commits and repository-only commits (scripts, documentation,
packaging):

```sh
git log --no-merges --reverse --oneline <previous tag>..<new tag> -- src/sound
```

This is why each driver change must be one commit that makes sense as a
kernel patch on its own.

## Developer Certificate of Origin

Add `Signed-off-by: Your Name <email>` to each commit (`git commit -s`),
certifying the [Developer Certificate of Origin](https://developercertificate.org/)
as described in `submitting-patches.rst`. Use a name and e-mail address
you are willing to have in the kernel history.

Authorship carries over to the upstream submission: whoever submits the
series to the kernel keeps you as the author (`From:`) and appends their
own `Signed-off-by:`. If several people wrote a change, each co-author
adds `Co-developed-by:` followed by their own `Signed-off-by:`.

## AI-assisted contributions

AI assistance is welcome but must be disclosed, following the kernel's
`Documentation/process/coding-assistants.rst` and `generated-content.rst`:

- end the commit message body with a sentence naming the tool and model,
  e.g. "This change was prepared with the assistance of <tool> (<model>).";
  the `Assisted-by:` tag described in `coding-assistants.rst` is not used
  here for now, because `checkpatch.pl` rejects it;
- say in the pull request what the tool did;
- an AI tool must never add `Signed-off-by`: only you can certify the
  DCO, and you must understand and be able to defend every line.

## Adding a kernel

The module includes internal ALSA HDA headers, which must match the
target kernel exactly. To add a kernel:

1. Get the kernel's source (for a distribution kernel, its source
   package or git tag) and compare `sound/hda/codecs/cirrus/cs420x.c`,
   `sound/hda/codecs/generic.h` and `sound/hda/common/{hda_local.h,
   hda_jack.h,hda_auto_parser.h}` with `src/` at the import commit.
2. Reuse a header set in `packaging/headers/` that matches, or add one
   containing only the headers that differ from `src/`.
3. Map the kernel release in `packaging/select-headers.sh` and add it to
   `tests/test-select-headers.sh`.
4. On that kernel, run `tests/test-stock-equivalence.sh`: the unmodified
   import must build to the same machine code as the stock module.
5. Test the fix on the hardware, then add the kernel to
   `BUILD_EXCLUSIVE_KERNEL` in `dkms.conf` and to the README. The
   automatic test on a MacBookAir6,x is enough to add a kernel; the
   README must say what was not tested. The MacBookAir4,2 is tested on
   demand (README, "Supported kernels") and does not hold a kernel back.

Kernels before 6.17 keep this driver in `sound/pci/hda/patch_cirrus.c`
and need a separate port (see the issue).

## Releasing

The version is written only in `VERSION`; `tests/test-version.sh`
checks that `dkms.conf` agrees with it, that the README does not
hard-code it, and that every release tag carries its own version.

`main` always carries the **next** version: after `v0.1.2` is released,
`VERSION` says `0.1.3`, so a build of `main` is never mistaken for a
release. Users following the README install the latest release tag.

1. Open one **release pull request** whose last commit bumps to the
   following version (`scripts/set-version.sh <next version>`). The
   commit before it is the last commit of the release. If the release
   needs another number than `VERSION` says (for example `0.2.0`), set
   it with `scripts/set-version.sh` in an earlier commit of the same
   pull request.
2. Merge it by fast-forward (rebase it on `main` first if needed: the tag
   goes on `main^`, which is the commit before the bump only when the
   bump is the last commit), then tag that commit and push the tag:

   ```sh
   git tag -s v<version> -m "v<version>" main^
   git push origin v<version>
   ```
3. Create the GitHub release from the tag (source only, no binaries).
   Releases are immutable once published.

GitHub rejects tags not named `v*` and does not allow moving or
deleting a tag. Install the pre-push hook so that mistakes are caught
before the tag leaves your machine:

```sh
ln -s ../../scripts/pre-push .git/hooks/pre-push
```

It refuses a push if `scripts/check-publish.sh` fails, and a tag that is
not a signed `vX.Y.Z` tag on a commit of the remote `main` whose
`VERSION` and `dkms.conf` say `X.Y.Z`.

## Conduct

This project follows the [Contributor Covenant](CODE_OF_CONDUCT.md).
