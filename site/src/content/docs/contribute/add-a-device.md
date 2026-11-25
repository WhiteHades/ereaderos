---
title: "Add a device"
description: "What a new e-reader needs."
---

A device is data, not a fork.

1. Run `ereaderosctl probe` on the device. It prints hardware names only, no serial numbers.
2. Add its entry to `src/runtime/ereaderos-device.c`: panel, touch, light, battery, clock and USB names.
3. Add its device tree and kernel configuration under `kernel/`.

Use source you may share. Do not add firmware, factory files or keys from any device; the system reads a device's own files from that device.
