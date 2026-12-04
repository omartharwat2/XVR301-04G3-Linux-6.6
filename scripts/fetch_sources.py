#!/usr/bin/env python3
"""Download + verify + extract the pinned upstream sources (kernel, BusyBox).

Idempotent: skips downloads/extractions that are already present and valid.
If offline, drop the two tarballs into the downloads/ dir manually and re-run.
"""
import argparse, hashlib, os, subprocess, sys, urllib.request

PINS = {
    "linux-6.6.163.tar.xz": {
        "url": "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.6.163.tar.xz",
        "sha256": "08ca57ee614714958ffc6aa6451e34fb96fc398001e7e16ff7fc6dbfccb94688",
        "dir": "linux-6.6.163",
    },
    "busybox-1.38.0.tar.bz2": {
        "url": "https://busybox.net/downloads/busybox-1.38.0.tar.bz2",
        "sha256": "34f9ea6ff8636f2c9241153b9114eefa9e65674a45318ae1ef95bb5f31c53bb2",
        "dir": "busybox-1.38.0",
    },
}

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--downloads", required=True)
    ap.add_argument("--src", required=True)
    a = ap.parse_args()
    os.makedirs(a.downloads, exist_ok=True)
    os.makedirs(a.src, exist_ok=True)
    for name, info in PINS.items():
        tar = os.path.join(a.downloads, name)
        if not (os.path.exists(tar) and sha256(tar) == info["sha256"]):
            print(f"[fetch] downloading {name}")
            try:
                urllib.request.urlretrieve(info["url"], tar)
            except Exception as e:
                sys.exit(f"download failed ({e}); place {name} in {a.downloads} manually")
        got = sha256(tar)
        if got != info["sha256"]:
            sys.exit(f"sha256 mismatch for {name}: {got} != {info['sha256']}")
        print(f"[fetch] {name} sha256 OK")
        dest = os.path.join(a.src, info["dir"])
        if not os.path.isdir(dest):
            print(f"[fetch] extracting {name} -> {dest}")
            subprocess.run(["tar", "-C", a.src, "-xf", tar], check=True)

if __name__ == "__main__":
    main()
