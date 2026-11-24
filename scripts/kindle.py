#!/usr/bin/env python3
"""Runs a command on the paired Kindle over its USB network, with stdin and
stdout passed through:  scripts/kindle.py 'COMMAND'
With several Kindles connected, KINDLE=XXXX picks the one named Kindle XXXX."""
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def ssh_args():
    base = ROOT / "private/access/kindle-paperwhite-4"
    wanted = os.environ.get("KINDLE", "").lower()
    links = []
    for link in json.loads(subprocess.run(["ip", "-j", "addr"], capture_output=True, check=True).stdout):
        mac = link.get("address", "")
        ipv4 = [a["local"] for a in link.get("addr_info", []) if a["family"] == "inet"]
        if mac.startswith("ee:49:") and mac.replace(":", "").endswith(wanted) and ipv4:
            links.append((link["ifname"], ipv4[0]))
    if len(links) != 1:
        raise RuntimeError("Connect one paired Kindle with a USB data cable, or set KINDLE=XXXX."
                           if links else "Connect the paired Kindle with a USB data cable.")
    interface, host = links[0]
    return ["ssh", "-F", "/dev/null", "-i", str(base / "id_ed25519"), "-p", "2233",
            "-o", "BindInterface=" + interface, "-o", "BindAddress=" + host,
            "-o", "HostKeyAlias=kindle-paperwhite-4",
            "-o", "IdentitiesOnly=yes", "-o", "PasswordAuthentication=no",
            "-o", "PreferredAuthentications=publickey",
            "-o", "KbdInteractiveAuthentication=no", "-o", "ForwardAgent=no",
            "-o", "ForwardX11=no", "-o", "ClearAllForwardings=yes",
            "-o", "PermitLocalCommand=no", "-o", "GlobalKnownHostsFile=/dev/null",
            "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
            "-o", "UserKnownHostsFile=" + str(base / "known_hosts"),
            "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=15",
            "-o", "ServerAliveCountMax=3", "root@" + host.rsplit(".", 1)[0] + ".2"]


if __name__ == "__main__":
    os.execvp("ssh", ssh_args() + sys.argv[1:])
