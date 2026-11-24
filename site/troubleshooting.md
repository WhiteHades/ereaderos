---
title: Troubleshooting
---

# Troubleshooting

The installer writes each step to `ereaderos-install.log` at the top of the Kindle drive.

## The installer stopped

When the installer stops, it changes nothing. Find the message it showed:

| Message | What to do |
| --- | --- |
| this is not a Kindle Paperwhite 4 (10th generation). | ereaderOS supports only this Kindle for now. |
| the 4G model is not supported yet. | Support for the 4G model is planned. |
| this Kindle software has no idme tool. | Update the jailbreak to the method kindlemodding.org gives for your firmware. |
| charge to at least 40% first. | Charge the Kindle, then install again. |
| the download is incomplete. Copy it to the Kindle again. | Download the ZIP again, then copy the `extensions` folder again. |
| free ... MB on the Kindle first. | Delete books you do not need, then install again. |
| the Kindle system partition is full. | Restart the Kindle, then install again. |
| the backup failed. / copying ... failed. | Restart the Kindle, then install again. |
| writing the start settings failed. | Restart the Kindle, then install again. |

## The installer on the computer does not open

The installer is not signed, so the computer asks once before it opens it.

- **Windows:** choose **More info**, then **Run anyway**.
- **macOS:** open **System Settings**, **Privacy & Security**, then choose **Open Anyway**.
- **Linux:** allow it to run as a program in the file properties, or run `chmod +x` on it.

## The installer on the computer


| Message | What to do |
| --- | --- |
| Connect the Kindle with a USB cable that carries data. | Try another cable or port. Charging-only cables do not carry data. |
| This Kindle is not jailbroken yet. | Follow step 3, then connect the Kindle again. |
| Free ... MB on the Kindle, then connect it again. | Delete books you do not need. |
| This is not a Kindle drive. | Connect the Kindle, not another drive. |
| GitHub has no ereaderOS release yet. | Try again later. |
| No connection to GitHub. | Check the internet, or download the ZIP into Downloads; the installer uses it. |
| The download is damaged. | Download it again. |
| The copy on the Kindle is damaged. / Copying failed. | Connect the Kindle again and copy again. |
| Eject the Kindle from the computer, then unplug it. | Eject it as for any drive: Explorer, Finder or the file manager. |

## KUAL does not show ereaderOS

The `ereaderos` folder must be inside the `extensions` folder at the top of the
Kindle drive: `extensions/ereaderos/config.xml`. Copy it again, then reopen KUAL.

## The Kindle started its own software after the install

The first start of ereaderOS did not run steadily, so the Kindle went back to
its own software. Nothing is lost. Open **KUAL**, choose **ereaderOS**, then
**Install ereaderOS** again. If it happens again, send `ereaderos-install.log`
with your question.

## The screen does not change

Press the power button once. If nothing happens within a minute, hold the power
button for 40 seconds to restart.

## LocalSend does not show the Kindle

- Over USB, use a cable that carries data, and open LocalSend on the computer.
- Over Wi-Fi, the phone and the Kindle must be on the same network, and
  **Settings**, **LocalSend**, **Receive books** must be on.

## Get help

Open an issue on [GitHub](https://github.com/WhiteHades/ereaderos/issues). Add
your Kindle's firmware version and the file `ereaderos-install.log`.
