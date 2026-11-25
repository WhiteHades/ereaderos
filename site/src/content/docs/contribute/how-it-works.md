---
title: "How it works"
description: "The parts, from power to page."
---

1. The factory boot loader starts the slot that ereaderOS set, or the factory software if a trial failed.
2. Linux starts with drivers for this board only.
3. A compressed, read-only system image is mounted. Nothing can change it.
4. The screen's waveform and the radio's calibration are read from the device's own factory partitions.
5. `ereaderosd` starts and watches everything: power key, sleep, Wi-Fi, USB and the interface.
6. The interface is one small C program that draws straight to the panel. KOReader starts only when you read.

A hardware watchdog restarts a device that hangs, and a trial that does not prove itself steady is never kept.
