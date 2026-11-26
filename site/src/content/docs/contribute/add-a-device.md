---
title: "Add a device"
description: "What a new e-reader needs."
---

A device is data, not a fork.

1. Describe it. On a jailbroken Kindle, open KUAL, then **ereaderOS**, then **Describe this Kindle**; on a device that runs ereaderOS, run `ereaderosctl probe`. Both run the same probe and write a draft device entry with hardware names only: no serial numbers, addresses or keys. On the Kindle it lands in `ereaderos-this-kindle.txt`, and the installer on a computer offers to share it.
2. Check the draft on the device and add it to `src/runtime/ereaderos-device.c`: panel, touch, power key, light and its levels, battery, clock, USB and Wi-Fi.
3. Add its device tree and kernel configuration under `kernel/`.

Use source you may share. Do not add firmware, factory files or keys from any device; the system reads a device's own files from that device.
