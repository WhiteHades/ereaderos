---
title: "Troubleshooting"
description: "What each message means and what to do."
---

The installer on the Kindle writes each step to `ereaderos-install.log` at the top of the Kindle drive.

## The installer on the Kindle stopped

A check in steps 1 and 2 stops before anything changes. For a later step, do what its message says below.

| Message | What to do |
| --- | --- |
| this Kindle is not supported yet. Its description is in ereaderos-this-kindle.txt: the installer on a computer can share it. | Only the Kindle Paperwhite 4 is supported for now. Connect the Kindle to a computer and open the installer: it offers to share the description, so this Kindle can be added. |
| the 4G model is not supported yet. | Only the Wi-Fi model is supported. |
| this Kindle software has no idme tool. | Update the Kindle software, jailbreak again, then install again. |
| charge to at least 40% first. | Charge, then install again. |
| the download is incomplete. Copy it to the Kindle again. | Download again, then copy the `extensions` folder again. |
| free ... MB on the Kindle first. | Remove books you do not need. |
| the Kindle system partition is full. | Restart the Kindle, then install again. |
| the backup failed. / copying ... failed. | Restart the Kindle, then install again. |
| the start files did not copy correctly. | Restart the Kindle, then install again. |
| writing the start settings failed. / selecting the start mode failed. | Restart the Kindle, then install again. The factory software starts until then. |

## The installer on the computer

| Message | What to do |
| --- | --- |
| Connect the Kindle with a USB cable that carries data. | Try another cable or port. |
| This is not a Kindle drive. | Reconnect the Kindle in USB drive mode. Check that its drive contains the `documents` and `system` folders. |
| This Kindle is not jailbroken yet. | Follow the [jailbreak guide](https://kindlemodding.org/jailbreak-wizard.html), install KUAL and reconnect the Kindle. |
| ereaderOS does not run on this Kindle yet. | Keep the factory software. See [Add a device](/contribute/add-a-device/) for how to share the device description. |
| Free ... MB on the Kindle, then connect it again. | Remove books you do not need. |
| Free 300 MB on the Kindle first. | Move files to your computer to free space, then try the copy again. |
| No connection to GitHub. | Check the internet, or put the ZIP in Downloads; the installer uses it. |
| GitHub has no ereaderOS release yet. | Check the [releases](https://github.com/WhiteHades/ereaderos/releases) for a Paperwhite 4 ZIP. If none is available, wait for the next release. |
| The download is damaged. | Download it again. |
| The copy is incomplete. / The copy on the Kindle is damaged. | Download the ZIP again. Reconnect the Kindle and repeat the copy before you open KUAL. |
| Copying failed. | Check the USB cable and free space. Reconnect the Kindle and run the installer again. It restores the previous folder if the copy stopped during replacement. |
| Eject the Kindle from the computer, then unplug it. | Eject it as you do for any drive. |

The installer is not signed, so the computer asks once. **Windows:** More info, Run anyway. **macOS:** System Settings, Privacy & Security, Open Anyway. **Linux:** allow it to run as a program.

## The Kindle started its factory software

The trial start did not run steadily, so the Kindle went back. Nothing is lost. Install again from KUAL.

## The screen does not change

Press the power button once. If nothing happens within a minute, hold it for 40 seconds to restart.

## The reader stops responding on USB

If a transfer is in progress, let it finish. Eject the Kindle if it appears as a drive, then unplug it. Open the cover and press the power button once if the sleep screen is still visible.

If this happens again, note which screen stayed visible, how long the Kindle was idle and whether the computer went to sleep. If you use [USB access](/owner/access/), check whether `ereaderosctl status` still responds before you disconnect.

## The magnetic cover does nothing

Open **Settings**, **Sleep** and check **Magnetic cover**. If closing the cover leaves Home on screen, use the power button to sleep and wake. The cover switch still needs a physical test on the Paperwhite 4.

If you use [USB access](/owner/access/), run `ereaderosctl status`. A working switch changes from `cover=open` to `cover=closed`. `cover=off` means the setting is disabled. `cover=unavailable` means the system cannot read the switch.

## The browser cannot send a book

Keep the Kindle awake on **Settings**, **LocalSend**, **Send from a browser**. Connect both devices to the same trusted Wi-Fi network. A guest network may prevent devices from reaching each other. Use the complete address on the screen, including `http://` and the port. If a code expires or a transfer stops, check **Files** for books that arrived, reopen the transfer screen and send only the missing books.

## LocalSend does not show the Kindle

- Over USB, use a cable that carries data.
- Over Wi-Fi, both must be on the same network, and **Settings**, **LocalSend**, **Receive books** must be on.
