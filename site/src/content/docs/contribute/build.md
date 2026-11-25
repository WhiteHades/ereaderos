---
title: "Build from source"
description: "The inputs, then one command, no root."
---

The source is on [GitHub](https://github.com/WhiteHades/ereaderos); it opens with the first release. A build runs on a Linux computer. It needs these host tools: `clang` 23, `make`, `fakeroot`, `dtc`, `rsync`, `xz`, `zstd`, `cpio`, `depmod`, `mkfs.erofs` and `qemu-arm-static`.

## Inputs

Put each one in `build/` of your checkout:

| Input | Where |
| --- | --- |
| Linux 7.3.6 source from kernel.org | `build/downloads/linux/linux-7.3.6.tar.xz` |
| Buildroot 2025.02.18 | `build/buildroot-2025.02.18` |
| The `arm-kindlehf-linux-gnueabihf` sysroot from KOReader's `koreader/kokindle` image (GCC, glibc 2.20), with `clang` 23 as its compiler | `build/c23-toolchain-v2/arm-kindlehf-linux-gnueabihf` |

Buildroot downloads the rest into `build/downloads` on the first build.

## Build

```sh
scripts/release.sh my1
```

This builds the Linux kernel, the Buildroot system and the images into `build/kindle-paperwhite-4/release/my1`.

```sh
scripts/install.sh my1    # on a connected Kindle, as a trial
scripts/package.sh my1    # the owner's ZIP
```

The [simulator](https://github.com/WhiteHades/ereader-simulator) runs a release on your computer.

## The Kindle on this site

The front page runs the interface itself, compiled to WebAssembly from the same C sources by `site/live/build.sh`. It needs [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) 34 in `build/wasi-sdk`, after one system build. The pages of its books are pictures taken from KOReader in the simulator.
