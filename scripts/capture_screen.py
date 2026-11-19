#!/usr/bin/env python3
"""Saves the Kindle's current screen as a PNG:  scripts/capture_screen.py OUT.png"""
import io
import subprocess
import sys
from PIL import Image
from kindle import ssh_args

out = sys.argv[1] if len(sys.argv) == 2 else sys.exit("usage: capture_screen.py OUT.png")
pgm = subprocess.run(ssh_args() + ["/usr/bin/ereaderosctl screenshot"], capture_output=True, check=True).stdout
Image.open(io.BytesIO(pgm)).save(out)
print(out)
