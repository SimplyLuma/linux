# Building the SM7125 (reatoll) kernel from source

## Publication status

The `sm7125` branch publishes the kernel source, the upstreamable device
tree and `luma/config/sm7125.fragment`. Luma requires family config
fragments, not per-device full configs, and does not accept decompiled DTBs.

The deployed `7.2.15-luma1-reatoll+` 1.20 kernel and its 806-module payload
were built earlier from head
`7312d6fb603e6e0b9e4fde83a72f9923182cf26f` using a full config captured
from `/proc/config.gz` (SHA-256
`0d32393376238f9850dab39f03d0b2c51b5d0c8d4d429b73aa599d28d8e810eb`).
That captured config and the older `arch/arm64/configs/reatoll_defconfig`
are intentionally not committed here. **The family fragment does not
reproduce the captured deployed config.**

The module manifest in SimplyLuma/luma verifies the deployed payload bytes.
That check is not a fresh kernel recompile and is not proof that the
published fragment produced the deployed Image or modules. Before any release
or phone deployment, build a new Image and modules from the reviewed head with
the procedure below and pass the device kernel gate on hardware. Binary
reproducibility across different build hosts is not claimed.

## Family-only config and build

Use a clean checkout and record its exact head. Clang/LLD 22.1.8 is the
deployed 1.20 toolchain lineage; a fresh build must record its own compiler
and resolved config rather than assume they are identical.

```sh
git clone https://github.com/arielrossolato/linux.git /ksrc
cd /ksrc
git checkout <reviewed-head>
test -z "$(git status --porcelain)"
git rev-parse HEAD

make ARCH=arm64 LLVM=1 defconfig
scripts/kconfig/merge_config.sh -m .config \
  luma/config/luma.fragment \
  luma/config/sm7125.fragment \
  luma/config/release.fragment
make ARCH=arm64 LLVM=1 olddefconfig

make ARCH=arm64 LLVM=1 LOCALVERSION=+ -j"$(nproc)" Image.gz modules
rm -rf /tmp/reatoll-modules
make ARCH=arm64 LLVM=1 LOCALVERSION=+ modules_install \
  INSTALL_MOD_PATH=/tmp/reatoll-modules
sha256sum .config
```

These commands produce a family-only bring-up config. An official Luma
release merges every family fragment selected for that release; use the
release manifest and record the resulting `.config` SHA-256. Configuration
hashes also contain toolchain-derived symbols, so compare them only on the
same toolchain.

`CONFIG_LOCALVERSION` comes from the fragments and `LOCALVERSION=+` adds
the trailing plus in the module vermagic. The Image and modules must come
from the same resolved config. For byte comparison with the deployed 1.20
modules, use the fixed source path `/ksrc`: DWARF `DW_AT_comp_dir` makes
module hashes path-sensitive. A different path or toolchain can produce a
working kernel with different bytes.

On native Fedora 44 AArch64, the luma repository's
`scripts/packages/build-kernel-modules-luma-reatoll.sh` checks the source
head and fragments, resolves the fragment config, and verifies every module
in the supplied `modules_install` tree before and after rpmbuild. Its
manifest explicitly records whether a full kernel recompile occurred; a
payload-only verification must not be presented as one.

## Device-tree provenance

The published source is
`arch/arm64/boot/dts/qcom/sm7125-realme-reatoll.dts`, on the family
`sm7125.dtsi`, with SPDX license identifiers.

The DTB in the historical boot-860 image has a different lineage: it was
recovered by decompiling the boot-851 DTB and applying a one-node text patch.
Luma forbids decompiled DTB inputs, so the recovered DTS, patch and helper
are not committed. Their base and final DTB SHA-256 digests are
`6b93a1e6a9d514a6e56227a2bd875bb6ee071c61799b2815f7a569924b799b4c` and
`282f337c00b5bcb81929f7c2b4f6a57f0636119073171ff7da5d830ba8e37818`.
Forensic reproduction evidence is available for maintainer review, and an
explicit exception for this historical lineage is requested in
[SimplyLuma/linux#12](https://github.com/SimplyLuma/linux/pull/12).

Until upstream decides that request and the in-tree DTB is built and
qualified, do not represent the deployed DTB as built from the published
source or substitute the in-tree DTB for the deployed boot artifact.

## Boot image

Boot image format: Android boot image header v2, page size 4096, DTB loaded
at `0x1f00000`. The command line and flashing flow live in
`devices/realme/reatoll/` in
[SimplyLuma/luma](https://github.com/SimplyLuma/luma). A fresh Image, DTB and
module set require the hardware gate before any phone deployment.
