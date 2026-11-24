---
title: "Your own apps"
description: "Any Linux program can be an app."
---

Put a folder with a `.desktop` file into `apps` on the Kindle drive. It shows in **Apps**, and it can open book formats if its `MimeType` names them.

```ini
[Desktop Entry]
Type=Application
Name=My reader
Exec=/mnt/us/apps/my-reader/run %f
MimeType=application/epub+zip;
```

A file with the same name as a built-in one replaces it. The **Terminal** app is a Linux shell.
