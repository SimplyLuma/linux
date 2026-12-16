# Luma Linux kernels

Kernel source for [Luma Mobile](https://simplyluma.com). Device support lives
in [SimplyLuma/luma](https://github.com/SimplyLuma/luma) under `devices/`; this
repository holds only kernels.

## Branches

One kernel for every ARM device: a base branch on the current upstream stable
series (`luma-7.2`) and one branch per SoC family, named as the upstream kernel
names the chip, lower case (`sm7250`, `sdm845`, `milos`, …), carrying only
patches on top of the base. `main` holds this README and is not built. The
current list and the full rules are in
[docs/kernel.md](https://github.com/SimplyLuma/luma/blob/main/docs/kernel.md).

## Contributing

- Open the pull request against your SoC family's branch, never against
  `luma-7.2` or `main`. No branch for your family yet? Ask in an issue at
  https://github.com/SimplyLuma/luma/issues; Luma creates it at the current
  base.
- Rebase onto the current base; no merge commits.
- Every commit carries its author's `Signed-off-by` (Developer Certificate of
  Origin): `git commit -s`, or `git rebase --signoff` for existing commits. A
  pull request with an unsigned commit is not merged.
- Real commits: original authors, `Link:` tags, licence and SPDX lines kept.
  Name the origin of anything from a vendor kernel.
- Device trees as source `.dts` on the family `.dtsi`, never decompiled.
- Config as the family fragment `luma/config/<family>.fragment`, not a full
  `.config` and none per device.
- Source only: no prebuilt modules, firmware blobs, archives, keys or secrets.
  Firmware is listed by name and hash in the device's manifest in
  SimplyLuma/luma.
- The device itself (`devices/<vendor>/<codename>/`) is a separate pull
  request in SimplyLuma/luma, against `devices/<codename>`
  ([docs/devices.md](https://github.com/SimplyLuma/luma/blob/main/docs/devices.md)).

## Tags: one per shipped kernel

Every kernel Luma distributes gets an annotated tag:

```
luma-<device>-<release>-<kernel release>
```

The tag message names the published file it corresponds to and the SHA-256 of
the boot image, kernel, DTB, `.config` and modules. That makes the tag the
complete corresponding source for that binary.

| Tag | Binary |
|---|---|
| [`luma-fp6-alpha1-7.1.2-luma-fp-ims1.gmu2.selinux1`](https://github.com/SimplyLuma/linux/tree/luma-fp6-alpha1-7.1.2-luma-fp-ims1.gmu2.selinux1) | Fairphone 6, Luma Mobile Alpha 1, `luma-mobile-alpha1-fp6-boot.bin` (`6b93fa90…`) and OS updates .21, .22 |

## Licence

Linux is GPL-2.0-only with the exceptions described in `COPYING` and
`LICENSES/` on each kernel branch.

If you received a Luma binary and cannot get its source here, open an issue at
https://github.com/SimplyLuma/luma/issues.
