#!/usr/bin/env python3
"""Runs a command on the paired Kindle over its USB network, with stdin and
stdout passed through:  scripts/kindle.py 'COMMAND'"""
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def ssh_args():
    base = ROOT / "private/access/kindle-paperwhite-4"
    interfaces = []
    for interface in Path("/sys/class/net").iterdir():
        try:
            if ((interface / "address").read_text().strip() == "ee:49:00:00:00:00"
                    and (interface / "device/driver").resolve(strict=True).name in ("cdc_ncm", "cdc_ether")):
                interfaces.append(interface.name)
        except OSError:
            continue
    if len(interfaces) != 1:
        raise RuntimeError("Connect the paired Kindle with a USB data cable.")
    return ["ssh", "-F", "/dev/null", "-i", str(base / "id_ed25519"), "-p", "2233",
            "-o", "BindInterface=" + interfaces[0],
            "-o", "BindAddress=192.168.7.1",
            "-o", "IdentitiesOnly=yes", "-o", "PasswordAuthentication=no",
            "-o", "PreferredAuthentications=publickey",
            "-o", "KbdInteractiveAuthentication=no", "-o", "ForwardAgent=no",
            "-o", "ForwardX11=no", "-o", "ClearAllForwardings=yes",
            "-o", "PermitLocalCommand=no", "-o", "GlobalKnownHostsFile=/dev/null",
            "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
            "-o", "UserKnownHostsFile=" + str(base / "known_hosts"),
            "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=15",
            "-o", "ServerAliveCountMax=3", "root@192.168.7.2"]


if __name__ == "__main__":
    os.execvp("ssh", ssh_args() + sys.argv[1:])
