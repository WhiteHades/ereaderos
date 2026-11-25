---
title: "SSH"
description: "Root access over the cable, with your key."
---

1. Put your public key in `ereaderos/ssh/authorized_keys` on the Kindle drive.
2. Connect the cable.
3. **Settings**, **Advanced**, **Device status** shows the address.

```sh
ssh root@10.47.N.2
```

SSH listens on the USB cable only and takes keys only, never a password.
