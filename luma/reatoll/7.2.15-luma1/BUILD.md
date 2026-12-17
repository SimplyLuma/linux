# Rebuilding the Realme 6 Pro (reatoll) 7.2.15-luma1 kernel

`config-7.2.15-luma1` is the exact configuration of the `7.2.15-luma1-reatoll+`
kernel that runs on the device: captured from the running kernel's
`/proc/config.gz`, built with clang/LLD 22.1.8. The hung-task and soft-lockup
detectors are enabled.

The device tree is in-tree:
`arch/arm64/boot/dts/qcom/sm7125-realme-reatoll.dts` (validated with dtc
1.8.1). The family config fragment `luma/config/sm7125.fragment` documents
the SM7125 additions over the Luma base; the full config here is the resolved
result.

## Building

Any host with clang/LLD 22.1.8 works (the shipped kernel was built in an
aarch64 chroot under qemu-user; that is a convenience, not a requirement).
The kernel Image and the modules must come from the same config: the module
ABI does not tolerate config drift between them.

```sh
git clone -b sm7125 https://github.com/SimplyLuma/linux.git
cd linux
O=../out-reatoll
mkdir "$O"
cp luma/reatoll/7.2.15-luma1/config-7.2.15-luma1 "$O/.config"
make O="$O" ARCH=arm64 LLVM=1 olddefconfig
```

`olddefconfig` must produce zero drift outside toolchain-derived symbols
(`CONFIG_CC_VERSION_TEXT` and friends). `CONFIG_LOCALVERSION` is
`-luma1-reatoll`; the trailing `+` of the running vermagic comes from the
build:

```sh
K="make O=$O ARCH=arm64 LLVM=1 LOCALVERSION=+"
$K -j"$(nproc)" Image.gz qcom/sm7125-realme-reatoll.dtb
$K -j"$(nproc)" modules
```

The kernel that goes into the boot image is `$O/arch/arm64/boot/Image.gz`
(~13 MB at this config; a ~20 MB Image means the fragment-only config was
used by mistake and will not boot the module-based root). The DTB is
`$O/arch/arm64/boot/dts/qcom/sm7125-realme-reatoll.dtb`.

Boot image: Android boot image header v2, page size 4096, DTB loaded at
`0x1f00000`. The command line and the flashing flow live in
`devices/realme/reatoll/` in
[SimplyLuma/luma](https://github.com/SimplyLuma/luma).
