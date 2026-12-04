# The 0x600 signature block — why we're not blocked

The stock `Program.bin` has a 256-byte high-entropy block at **0x600**. Its size
(exactly RSA-2048) and the presence of an RSA public key in the stock rootfs
(`firmware_analysis/rootfs/.pub_key`, "N = 80234333C5DD…") strongly indicate the
**vendor update application / web updater verifies an RSA-2048 signature** over
the image (or its header/table). We cannot forge it and will not try.

**This does not block us**, because we do not use the vendor update path:

1. **Boot is CRC-only.** U-Boot loads the kernel from NOR and `bootm` validates
   the legacy-uImage CRC32 — no RSA (confirmed in the boot log: "Verifying
   Checksum ... OK", never an RSA step). A self-built kernel boots.
2. **You have U-Boot + a root shell.** We flash the kernel region directly with
   `sf write` (docs/FLASHING.md), bypassing the signed updater entirely.

Our packed `bin/Program.bin` therefore leaves the 0x600 block **zeroed** (it is
unsigned on purpose). You *may* try the vendor `update` command with it, but
expect a signature/verify rejection — fall back to `sf write`, which is the
supported path for this project.

Contrast: the Hikvision unit in `../../hik/.../_new_sys` is secure-boot
(`sec-chip`) and RSA-verifies the kernel in U-Boot, so no unsigned kernel can
boot there. This UNIVIEW unit has no such lock.
