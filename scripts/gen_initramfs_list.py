#!/usr/bin/env python3
"""Generate a gen_init_cpio directive list for CONFIG_INITRAMFS_SOURCE.

Usage: gen_initramfs_list.py <overlay_dir> <busybox_path> <out_list>
Emits dirs/files/symlinks from the overlay (all uid/gid 0), the static
busybox at /bin/busybox, and the minimal device nodes PID 1 needs.
No host root required: device nodes are declared, not created.
"""
import os, sys, stat

def main():
    overlay, busybox, out = sys.argv[1], sys.argv[2], sys.argv[3]
    overlay = os.path.abspath(overlay)
    busybox = os.path.abspath(busybox)
    lines = []
    # Base directory skeleton
    for d in ["/dev","/proc","/sys","/tmp","/run","/var","/var/run","/var/log",
              "/root","/bin","/sbin","/usr","/usr/bin","/usr/sbin","/etc",
              "/dev/pts","/dev/shm","/mnt"]:
        lines.append(f"dir {d} 0755 0 0")
    # Essential device nodes
    lines.append("nod /dev/console 0600 0 0 c 5 1")
    lines.append("nod /dev/null 0666 0 0 c 1 3")
    lines.append("nod /dev/kmsg 0644 0 0 c 1 11")
    lines.append("nod /dev/tty 0666 0 0 c 5 0")
    lines.append("nod /dev/ttyS0 0660 0 0 c 4 64")
    lines.append("nod /dev/zero 0666 0 0 c 1 5")
    # BusyBox
    lines.append(f"file /bin/busybox {busybox} 0755 0 0")
    # Overlay contents (dirs already covered create duplicates-> skip root dirs we listed)
    seen_dirs = set(["/dev","/proc","/sys","/tmp","/run","/var","/var/run",
                     "/var/log","/root","/bin","/sbin","/usr","/usr/bin",
                     "/usr/sbin","/etc","/dev/pts","/dev/shm","/mnt","/"])
    for root, dirs, files in os.walk(overlay):
        rel = "/" + os.path.relpath(root, overlay)
        rel = "/" if rel == "/." else rel.rstrip("/")
        if rel not in seen_dirs and rel != "/":
            lines.append(f"dir {rel} 0755 0 0")
            seen_dirs.add(rel)
        for name in sorted(files):
            src = os.path.join(root, name)
            dst = (rel.rstrip("/") + "/" + name) if rel != "/" else "/" + name
            if os.path.islink(src):
                target = os.readlink(src)
                lines.append(f"slink {dst} {target} 0777 0 0")
            else:
                mode = "0755" if (os.stat(src).st_mode & stat.S_IXUSR) else "0644"
                if dst == "/etc/shadow":
                    mode = "0600"
                lines.append(f"file {dst} {os.path.abspath(src)} {mode} 0 0")
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"wrote {out} ({len(lines)} entries)")

if __name__ == "__main__":
    main()
