"""Which qemu-system-arm.exe to run.

tools/qemu-fb holds QEMU built by tools/build_qemu_fb.sh with
patches/qemu-11.1.0-imx6-lcdif.patch. Besides the LCD controller, that patch
runs the i.MX6 GPT's ipg_clk_highfreq source at the 3 MHz the NAC vendor
kernel assumes; with stock QEMU (66 MHz) the guest clock runs many times too
fast and firmware timers fire early. Prefer the patched build when present.
"""
import sys
from pathlib import Path

BASE = Path(__file__).resolve().parents[1]
PATCHED = BASE/'tools/qemu-fb/qemu-system-arm.exe'
STOCK = BASE/'tools/qemu/qemu-system-arm.exe'
_warned = False


def qemu_exe():
    global _warned
    if PATCHED.is_file():
        return PATCHED
    if not _warned:
        _warned = True
        print('Warning: using stock QEMU; the guest clock runs fast (build tools/qemu-fb with '
              'tools/build_qemu_fb.sh)', file=sys.stderr, flush=True)
    return STOCK
