---
title: "Build from source"
description: "One command, no root."
---

```sh
scripts/release.sh my1
```

This builds the Linux kernel, the Buildroot system and the images into `build/kindle-paperwhite-4/release/my1`. It needs a Linux computer.

```sh
scripts/install.sh my1    # on a connected Kindle, as a trial
scripts/package.sh my1    # the owner's ZIP
```

The [simulator](https://github.com/WhiteHades/ereader-simulator) runs a release on your computer.
