---
title: Install ereaderOS
---

# Install ereaderOS

This takes 30 to 60 minutes. Most of it is the jailbreak. Read each step to the end before you do it.

## Before you start

You need:

- A Kindle Paperwhite 4 (10th generation, 2018), Wi-Fi model.
- A computer and a USB cable that carries data.
- A charge of at least 40%.
- 300 MB of free space on the Kindle. The installer frees 100 MB of it again when it is done.

Your books, notes and Kindle software stay on the Kindle. ereaderOS starts beside them.

## 1. Check your Kindle

1. On the Kindle, open **Settings**, then **Device Options**, then **Device Info**.
2. Write down the **serial number** and the **firmware version**.

The 4th to 6th characters of a Paperwhite 4 serial number are one of:
`0PP 0T1 0T2 0T3 0T4 0T5 0T6 0T7 0TJ 0TK 0TL 0TM 0TN 102 103 16Q 16R 16S 16T 16U 16V`.
If yours is not in this list, ereaderOS does not support your Kindle yet.

## 2. Stop automatic updates

An update can close the way in. Do this before you connect to Wi-Fi again.

1. Turn on **Airplane Mode**.
2. Follow [Prevent automatic updates](https://kindlemodding.org/jailbreaking/prevent-auto-update/) on kindlemodding.org.

## 3. Jailbreak

The jailbreak lets the Kindle run software that Amazon did not sign. The right method depends on your firmware version.

1. Open [Find my Jailbreak](https://kindlemodding.org/jailbreak-wizard.html) on kindlemodding.org.
2. Enter the first 8 characters of your serial number and your firmware version.
3. Follow the method it gives you, to the end.
4. Install KUAL, the Kindle app launcher, as the guide shows in
   [What's next](https://kindlemodding.org/jailbreaking/whats-next/index.html).

When KUAL opens on your Kindle, the jailbreak is complete.

## 4. Download ereaderOS

1. Download `ereaderos-0.0.1-kindle-paperwhite-4.zip` from the
   [latest release](https://github.com/WhiteHades/ereaderos/releases/latest).
2. Open the ZIP on your computer. It contains one folder, `extensions`.

To check the download, compare its SHA-256 with the `.sha256` file beside it on the release page.

## 5. Copy it to the Kindle

1. Connect the Kindle to the computer with the USB cable. It shows as a drive named **Kindle**.
2. Copy the `extensions` folder from the ZIP to the top of that drive. If the computer asks, merge the folders.
3. Eject the Kindle, then unplug the cable.

## 6. Install

1. On the Kindle, open **KUAL**.
2. Choose **ereaderOS**, then **Install ereaderOS**.

The screen shows six steps. The installer checks your Kindle and the download,
keeps a backup, copies ereaderOS and restarts. If it stops, it shows why and
changes nothing; see [Troubleshooting](troubleshooting.md).

## 7. First start

The Kindle restarts into ereaderOS within about a minute. The first start is a
trial: if ereaderOS does not run steadily, the Kindle starts its own software
again, and ereaderOS tells you on its next start.

Next: [Use ereaderOS](use.md).
