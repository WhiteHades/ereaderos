---
title: "Your own updates"
description: "Trust your own signing key."
---

1. Make an Ed25519 key and keep it offline.
2. Put its public key, as one line of 64 hexadecimal digits, in `ereaderos/update-keys` on the Kindle drive.
3. Build a release, then sign it:

```sh
UPDATE_KEY=my-key.pem scripts/update.sh my1 > my.update
```

Copy the file to the device, then choose **Settings**, **Software update**, **Install the update file**.
