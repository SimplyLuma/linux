# Building the SM7125 (reatoll) kernel from source

## Publication status and parity scope

The `sm7125` branch publishes the kernel source, the upstreamable device
tree and the Luma family config fragments. Luma family fragments remain the
release inputs; no captured full per-device config, decompiled DTB, generated
key, module, boot image or other generated binary is committed here.

The deployed `7.2.15-luma1-reatoll+` 1.20 kernel and its 806-module payload
were built earlier from head
`7312d6fb603e6e0b9e4fde83a72f9923182cf26f` using a full config captured
from `/proc/config.gz` (SHA-256
`0d32393376238f9850dab39f03d0b2c51b5d0c8d4d429b73aa599d28d8e810eb`).
That captured config and the older `arch/arm64/configs/reatoll_defconfig`
are intentionally not committed. The family fragments alone do not reproduce
the captured deployed config.

`luma/reatoll/7.2.15-luma1/sm7125-reatoll-parity.fragment` is a reviewed
device bring-up overlay, not a new family or release fragment. It preserves
the working 1.20 settings while retaining the requested Control-Flow
Integrity, BTF and module-signing options. On the pinned toolchain its
resolved target is SHA-256
`484c4b114980f2186b4a554f18aff1384c4e0463b526e00bdbdb7ceb83ccffd3`.
The overlay itself has SHA-256 `ce27299dd6e88b6ca422aec595b7028a7eae50433c61eea600600a9f096120e3`.

The target differs from the captured working config only by the three
explicit feature changes (`CONFIG_CFI`, `CONFIG_DEBUG_INFO_BTF` and
`CONFIG_MODULE_SIG` from `n` to `y`) and 24 reviewed Kconfig
default/dependency additions. No working symbol is removed, no working
enabled option is lost, and no working built-in/module choice changes.
This is a config-parity gate, not a claim of binary or hardware equivalence.

## Exact parity config and build

Use a clean checkout and record its exact head. Clang/LLD 22.1.8 is the
deployed 1.20 toolchain lineage; configuration hashes also contain
toolchain-derived symbols, so compare them only on the same toolchain.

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
scripts/kconfig/merge_config.sh -m .config \
  luma/reatoll/7.2.15-luma1/sm7125-reatoll-parity.fragment
make ARCH=arm64 LLVM=1 olddefconfig

test "$(sha256sum .config | cut -d' ' -f1)" = \
  484c4b114980f2186b4a554f18aff1384c4e0463b526e00bdbdb7ceb83ccffd3
```

The overlay is intentionally merged after `release.fragment` for this
device parity build. This documents a separate bring-up overlay; it does not
change the documented Luma family/release fragment order.

### Module-signing key generation without Kconfig drift

Do not prepend the OpenSSL binary directory to `PATH`: `certs/Kconfig` probes
`openssl` and can enable different signature algorithms, changing the resolved
config. Keep `openssl` absent from `PATH` during defconfig, olddefconfig,
syncconfig and the build. Use the native binary only through an absolute-path
make override, and pass the same override to every subsequent target:

```sh
test -z "$(command -v openssl || true)"
gen_key_override='cmd_gen_key=/opt/openssl-aarch64/bin/openssl req -new -nodes -utf8 -$(CONFIG_MODULE_SIG_HASH) -days 36500 -batch -x509 -config $< -outform PEM -out $@ -keyout $@ $(keytype-y) 2>&1'

make ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" certs/
make ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" certs/
make ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" olddefconfig
```

The supported early gate is `certs/`; there is no top-level
`certs/signing_key.pem` target. The second `certs/` invocation must reuse the
key without regenerating it. Recheck the exact config hash after key
generation and after post-key olddefconfig. The private key is generated
locally and must never be committed.

### Image, modules and DTB

```sh
make -j6 ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" \
  Image.gz modules
make -j6 ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" \
  qcom/sm7125-realme-reatoll.dtb
make -j6 ARCH=arm64 LLVM=1 LOCALVERSION=+ "$gen_key_override" \
  INSTALL_MOD_PATH=/tmp/reatoll-modules modules_install

test "$(sha256sum .config | cut -d' ' -f1)" = \
  484c4b114980f2186b4a554f18aff1384c4e0463b526e00bdbdb7ceb83ccffd3
test -z "$(git status --porcelain)"
sha256sum arch/arm64/boot/Image.gz \
  arch/arm64/boot/dts/qcom/sm7125-realme-reatoll.dtb
```

The Image and modules must come from the same resolved config. Compare the
installed module path set with the reviewed 806-module deployed manifest;
missing or unexpected paths fail the parity gate. Signed module bytes may
differ because the signing key and DWARF compilation directory differ, so
byte parity and cross-host reproducibility are not claimed.

`CONFIG_LOCALVERSION` comes from the fragments and `LOCALVERSION=+` adds
the trailing plus in the module vermagic. For any byte comparison with the
historical 1.20 modules, use the fixed source path `/ksrc`: DWARF
`DW_AT_comp_dir` makes module hashes path-sensitive.

On native Fedora 44 AArch64, the luma repository's
`scripts/packages/build-kernel-modules-luma-reatoll.sh` checks the source
head and fragments and verifies supplied module payloads before and after
rpmbuild. Its manifest must distinguish payload-only verification from a
full kernel recompile.

## Device-tree provenance

The published source is
`arch/arm64/boot/dts/qcom/sm7125-realme-reatoll.dts`, on the family
`sm7125.dtsi`, with SPDX license identifiers.

The DTB in the historical boot-860 image has a different lineage and is not
part of this contribution. No exception to Luma's source-only rule is
requested. Recovered decompiled material and helpers remain outside git and
will not be submitted.

Build the in-tree DTB from this source and qualify it on hardware before
representing it as the deployed DTB source or substituting it for the deployed
boot artifact. The current in-tree DTB hash does not match boot-860; this is
a hard stop for flashing, not a successful hardware gate.

## Boot image and reproducibility limits

Boot image format: Android boot image header v2, page size 4096, DTB loaded
at `0x1f00000`. The command line and flashing flow live in
`devices/realme/reatoll/` in
[SimplyLuma/luma](https://github.com/SimplyLuma/luma).

Exact source head, fragment hashes, toolchain, resolved config, build log and
module manifests make the procedure auditable and repeatable. They do not by
themselves guarantee identical signed bytes on another host or prevent a
runtime regression. A fresh Image, DTB and module set still require the
separately authorized hardware gate before any phone deployment.
