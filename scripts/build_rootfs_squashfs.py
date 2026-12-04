#!/usr/bin/env python3
"""Build the XVR301-04G3 fresh BusyBox root filesystem as a squashfs image
(program.img) that the STOCK vendor kernel mounts read-only at /dev/mtdblock5.

Matches the stock rootfs format so the vendor kernel's squashfs decompressor
accepts it:  squashfs 4.0, XZ compression, 1 MiB block size.

Layout produced:
  /bin/busybox                 static musl ARM busybox
  /bin/sh -> /bin/busybox      (+ curated applet symlinks, all -> /bin/busybox)
  /sbin/init -> /bin/busybox   PID1 (default kernel init path; stock bootargs work)
  /init                        kept for parity / mainline initramfs path
  /etc/{inittab,init.d/rcS,passwd,group,shadow,profile,hostname}
  /dev/{console,null,ttyS0,watchdog,mtdblock0..10}  baked nodes (pre-devtmpfs)
  standard dirs (proc sys dev tmp run var root mnt lib ...)

Nothing from the vendor rootfs is copied in.
"""
import os, sys, shutil, subprocess, stat, tempfile, argparse

# Applets we expose as real symlinks (the rest resolve via standalone ash).
APPLETS = """
sh ash hush init mount umount mkdir rmdir mknod mdev watchdog reboot halt
poweroff getty login ls cat echo cp mv rm ln ps kill killall dmesg uname
hostname ifconfig ip route vi more less grep egrep sed awk cut head tail sort
sleep usleep chmod chown df du free sync insmod rmmod lsmod modprobe cttyhack
env printenv top find which id date mount umount dd hexdump xxd od strings
tar gzip gunzip zcat wget nc ping stty tty clear reset mkfifo touch stat
md5sum sha256sum basename dirname sort uniq wc tr expr test true false yes
""".split()

# Device nodes baked into the image (major,minor). devtmpfs re-populates /dev
# at boot; these guarantee a console before that mount.
NODES = [
    ("dev/console",  stat.S_IFCHR, 0o600, 5, 1),
    ("dev/null",     stat.S_IFCHR, 0o666, 1, 3),
    ("dev/zero",     stat.S_IFCHR, 0o666, 1, 5),
    ("dev/tty",      stat.S_IFCHR, 0o666, 5, 0),
    ("dev/ttyS0",    stat.S_IFCHR, 0o600, 4, 64),
    ("dev/watchdog", stat.S_IFCHR, 0o600, 10, 130),
]
NODES += [(f"dev/mtdblock{i}", stat.S_IFBLK, 0o600, 31, i) for i in range(11)]

DIRS = ["bin", "sbin", "usr/bin", "usr/sbin", "lib", "etc", "etc/init.d",
        "dev", "dev/pts", "dev/shm", "proc", "sys", "tmp", "run",
        "var", "var/run", "var/log", "root", "mnt"]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--busybox", required=True)
    ap.add_argument("--overlay", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--max-size", type=lambda x: int(x, 0), default=0xCA0000,
                    help="partition budget (flash 0x2d0000..0xf70000)")
    args = ap.parse_args()

    staging = tempfile.mkdtemp(prefix="xvr301-rootfs-")
    try:
        for d in DIRS:
            os.makedirs(os.path.join(staging, d), exist_ok=True)
        # busybox
        bb = os.path.join(staging, "bin/busybox")
        shutil.copy2(args.busybox, bb)
        os.chmod(bb, 0o755)
        # applet symlinks -> /bin/busybox (absolute; root is the mount point)
        for app in sorted(set(APPLETS)):
            for d in ("bin", "sbin", "usr/bin", "usr/sbin"):
                # put each applet once, in bin/ (standalone shell finds the rest)
                break
            link = os.path.join(staging, "bin", app)
            if app == "busybox":
                continue
            if not os.path.lexists(link):
                os.symlink("/bin/busybox", link)
        # init must be at /sbin/init (default kernel init path)
        os.symlink("/bin/busybox", os.path.join(staging, "sbin/init"))
        os.symlink("/bin/busybox", os.path.join(staging, "linuxrc"))
        # overlay (etc/*, init script)
        for root, dirs, files in os.walk(args.overlay):
            rel = os.path.relpath(root, args.overlay)
            dst_root = staging if rel == "." else os.path.join(staging, rel)
            os.makedirs(dst_root, exist_ok=True)
            for f in files:
                s = os.path.join(root, f); d = os.path.join(dst_root, f)
                shutil.copy2(s, d)
        # /init executable
        ip = os.path.join(staging, "init")
        if os.path.exists(ip):
            os.chmod(ip, 0o755)
        os.chmod(os.path.join(staging, "etc/init.d/rcS"), 0o755)

        # mksquashfs with pseudo device nodes (no root needed)
        pseudo = []
        for path, kind, mode, major, minor in NODES:
            t = "c" if kind == stat.S_IFCHR else "b"
            pseudo.append(f"{path} {t} {mode & 0o7777:o} 0 0 {major} {minor}")
        pf = os.path.join(staging, ".pseudo")
        open(pf, "w").write("\n".join(pseudo) + "\n")

        if os.path.exists(args.out):
            os.remove(args.out)
        cmd = ["mksquashfs", staging, args.out,
               "-comp", "xz", "-b", "1048576",
               "-noappend", "-all-root", "-no-exports",
               "-pf", pf,
               "-e", ".pseudo"]
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)

        sz = os.path.getsize(args.out)
        print(f"\nprogram.img: {sz} bytes (0x{sz:x})  budget 0x{args.max_size:x}")
        if sz > args.max_size:
            sys.exit(f"ERROR: image {sz} exceeds partition budget {args.max_size}")
        print(f"headroom: {args.max_size - sz} bytes")
    finally:
        shutil.rmtree(staging, ignore_errors=True)

if __name__ == "__main__":
    main()
