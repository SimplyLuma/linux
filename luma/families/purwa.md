# purwa

Qualcomm Snapdragon X Plus X1P-42-100 (Purwa) laptops and tablets.

Base: upstream `v7.3` (`c03c1a14507dfaf8b856c2608f9ac216021fc222`). Moves to
`luma-7.3` when that base exists, then follows the family rules in
SimplyLuma/luma `docs/kernel.md`.

## Source

One commit per patch, in the order of SimplyLuma/luma
`config/kernel/acer-a14-11m-7.3.json` (luma commit `02e8f556c`), each with an
`Origin:` trailer:

- 55 patches from miasvanklei/Gentoo-overlay
  `c570db86262ffac9b636acf45b1557c06e0d7ebd`,
  `sys-kernel/vanilla-kernel/files/` (the Surface Pro 12-inch kernel); the
  files have no mail headers, so the author is the first `Signed-off-by:`
  and the subject is the file name. Without a `Signed-off-by:` the
  author is unknown and the commit says so. Each case has an
  `Author-Source:` trailer.
- 17 patches carried in SimplyLuma/luma `patches/linux-surface-pro12/7.3`
  (headerless ones: first `Signed-off-by:`, else the author of the luma
  commit that added the file).
- 3 Acer Aspire 14 AI (A14-11M) commits: the `acer,aspire-a14-11m` binding,
  the QSEECOM allowlist entry, and the device tree
  `x1p42100-acer-aspire-14-ai.dts` (from birkskyum's draft, gist
  f4cfc5f07ff54c6a20b43f2c514bcfc1 rev 0787d1d3d4, BSD-3-Clause).

Licence: GPL-2.0-only (device tree: BSD-3-Clause, as its SPDX line says).

Tree proof: the tree of the last imported commit equals the source lock's
prepared tree (linux-7.3.tar.xz + the 75 patches) except for one symlink
spelling the tarball extraction normalises
(`tools/testing/selftests/powerpc/primitives/asm/asm-compat.h`, same target).

## Configuration

- `luma/config/acer-a14-11m.fragment`: the A14-11M selections (Purwa drivers
  without Surface Aggregator, binder, `QCOM_QSEECOM_UEFISECAPP=y`,
  `NTFS3_FS=m`) over Fedora's 7.2.11-200.fc44 aarch64 configuration
  (`kernel-core-7.2.11-200.fc44.aarch64.rpm`, config sha256
  `a51ef35e4ec68f0d066eb90550d9dae3c9ea7b93c91709653d86ba0778a95de6`).
- `luma/config/acer-a14-11m.config`: the resolved configuration
  (`merge_config.sh -m` of both, `olddefconfig`), release
  `7.3.0-1.luma.acera14.fc44.aarch64`. Builds copy it to `.config` and run
  `olddefconfig`; the result must not change.

## Tags

- `luma-kernel-7.3.0-1.luma.acera14.fc44.aarch64`: kernel-acer-a14-11m
  7.3.0-1.luma.acera14.
