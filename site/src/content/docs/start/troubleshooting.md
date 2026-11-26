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
| Free ... MB on the Kindle, then connect it again. | Remove books you do not need. |
| No connection to GitHub. | Check the internet, or put the ZIP in Downloads; the installer uses it. |
| The download is damaged. | Download it again. |
| Eject the Kindle from the computer, then unplug it. | Eject it as you do for any drive. |

The installer is not signed, so the computer asks once. **Windows:** More info, Run anyway. **macOS:** System Settings, Privacy & Security, Open Anyway. **Linux:** allow it to run as a program.

## The Kindle started its factory software

The trial start did not run steadily, so the Kindle went back. Nothing is lost. Install again from KUAL.

## The screen does not change

Press the power button once. If nothing happens within a minute, hold it for 40 seconds to restart.

## LocalSend does not show the Kindle

- Over USB, use a cable that carries data.
- Over Wi-Fi, both must be on the same network, and **Settings**, **LocalSend**, **Receive books** must be on.
