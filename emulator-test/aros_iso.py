# SPDX-License-Identifier: MPL-2.0
"""Build a temporary BIOS boot CD from an upstream AROS x86-64 ISO."""
import re
import shutil
import subprocess


def patch_grub(text, serial=False):
    """Select the default AROS kernel and optionally mirror debug output to COM1."""
    text, timeouts = re.subn(r"(?m)^set timeout=\d+ *$", "set timeout=0", text, count=1)
    entry = re.search(r"(?m)^ *multiboot2 +/boot/pc(?:-smp)?/bootstrap\.xz\b.*$", text)
    if not timeouts or not entry:
        raise ValueError("unexpected grub.cfg layout in the AROS ISO")
    if serial and "debug=serial" not in entry.group().split():
        text = text[:entry.end()] + " debug=serial" + text[entry.end():]
    return text


def remaster(run_checked, base_iso, iso, staging, maps, serial):
    grub = staging / "grub.cfg"
    run_checked([shutil.which("xorriso"), "-osirrox", "on", "-indev", base_iso,
                 "-extract", "/boot/grub/grub.cfg", grub],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    grub.chmod(0o644)
    grub.write_text(patch_grub(grub.read_text(encoding="ascii"), serial), encoding="ascii")
    maps = [*maps, "-map", grub, "/boot/grub/grub.cfg"]
    # The vanilla ISO is a GPT hybrid whose partitions xorriso cannot replay;
    # QEMU needs only the BIOS El Torito image, rebuilt with GRUB's boot info.
    run_checked([shutil.which("xorriso"), "-indev", base_iso, "-outdev", iso, *maps,
                 "-boot_image", "any", "discard",
                 "-boot_image", "any", "cat_path=/boot.catalog",
                 "-boot_image", "grub", "bin_path=/boot/grub/i386-pc/eltorito.img",
                 "-boot_image", "any", "emul_type=no_emulation",
                 "-boot_image", "any", "load_size=2048",
                 "-boot_image", "any", "boot_info_table=on",
                 "-boot_image", "grub", "grub2_boot_info=on"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
