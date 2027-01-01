**English** | [Українська](README.e72.uk.md)

# rapuyama-linux for the Nokia E72 (branch `e72`)

A fork of [fluffleswaffles/rapuyama-linux](https://github.com/fluffleswaffles/rapuyama-linux) for
the Nokia E72 (RM-530). The system build, the desktop and the documentation live in
[e72-linux](https://github.com/pahomov-and/e72-linux); the kernel in
[e72-kernel](https://github.com/pahomov-and/e72-kernel) (a fork of fluffleswaffles/linux, branch
`e72`). From this tree e72-linux builds:

| Path | What |
|---|---|
| `linux/stage0` | the Symbian side: the LinuxE72 loader app (`linuxe72.sis`), `e72logs`, `e72dump` |
| `linux/initramfs` | the first scripts of Linux: `init.sh`, the E72 hooks `e72-boot.sh` (boot) and `e72-shutdown.sh` (reboot, power off) and helpers |
| `linux/e5-cell` | the modem runtime `e72rt` (Nokia's own modem firmware run as a Linux process), `e5gprs`, `pnping`, the `e72mem` module, the flight recorder (`sim/e72rr.c`), the modem boot script `e72-mobile-boot.sh` |

Not used by e72-linux: `linux/boot/e72*.dts` and `linux/kernel/build-e72*.sh` (the kernel, its
device trees and configs are in e72-kernel), and the submodule `linux/kernel/linux`.

## History of branch `e72`

| Layer | Commits | Source |
|---|---|---|
| upstream | as is | fluffleswaffles/rapuyama-linux `e5-port` at 2e30eb9 |
| the E72 port | 3, author kept | [NathansLab/nokia-e72-linux](https://github.com/NathansLab/nokia-e72-linux) (`tools/apply-to-upstream.sh`, `loader/0001-loader-e72.patch`, `cell/`) |
| e72-linux changes | one per former patch | until 2026-12-06 kept as `e72-linux/patches/{e72,cell,cell-boot}/*.patch`; each commit message ends with the old patch name, so references like `cell/0017` in the code and the docs still lead here |

The sound through the modem DSP (`dsppcm`, `e72pcm`, `e72-audiod`) started here as `cell/0028` and
moved to e72-linux (`audio/`): it is our own code and needs nothing from this tree.

The ensymble change of the E72 port (run diagnostic apps on install) is in a submodule; e72-linux
applies it at build time.

## Working with it

e72-linux builds what is in `../rapuyama-linux` now, HEAD plus uncommitted changes (`E72_RAPUYAMA`),
the same way as the kernel. Upstream is the remote `upstream`:

```sh
git fetch upstream e5-port
git log --oneline e72..upstream/e5-port
git rebase upstream/e5-port e72        # then rebuild and test on the phone
```

Pull requests to upstream: one topic per branch made from `upstream/e5-port`. The E72 port commits
are Nathan Scheufele's: they go upstream from him or with his agreement.

## Licence

Upstream rapuyama-linux declares no licence of its own; some of its files carry
`SPDX-License-Identifier: GPL-2.0-only`. This fork is published so that the E72 port can be
reproduced and fixes can go back upstream; the upstream parts remain the property of their
authors, and the fork will be removed or relicensed at their request. Files written for the E72 in
e72-linux (the flight recorder, the modem runtime changes) are GPL-2.0, as marked in
their SPDX headers.
