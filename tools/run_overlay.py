"""Run tools/run.py with an opt-in overlay added on top of images/render.cpio.gz.

The overlay's files land in the guest's /tmp/nac next to the regular payload, so
flag files and hook scripts there switch on experiment-only behaviour. The base
image and the firmware stay untouched; the combined image is images/<name>.cpio.gz.

Usage: python tools/run_overlay.py <overlay-dir> <image-name> [run.py arguments...]
Example (native main screen):
  python tools/run_overlay.py guest/overlays/main-screen main-screen --hmi-display-probe
      --display-on --seconds 120 --command-timeout 300 --observe-seconds 900 --name main-screen
"""
from pathlib import Path
import gzip
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_initrd import pack  # noqa: E402
import run  # noqa: E402

BASE = Path(__file__).resolve().parents[1]


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    overlay = Path(sys.argv[1]).resolve()
    if not overlay.is_dir():
        raise SystemExit(f'Overlay directory not found: {overlay}')
    image = f'images/{sys.argv[2]}.cpio.gz'
    base = BASE/'images/render.cpio.gz'
    if not base.is_file():
        raise SystemExit('images/render.cpio.gz is missing; run tools/pack_initrd.py guest images/render.cpio.gz')
    (BASE/image).write_bytes(pack(gzip.decompress(base.read_bytes()), overlay))
    print(f'Packed {image}', flush=True)

    class ProbePath(type(Path())):
        def __truediv__(self, path):
            if path == 'images/render.cpio.gz':
                path = image
            return super().__truediv__(path)

    run.BASE = ProbePath(run.BASE)
    sys.argv = ['run.py', *sys.argv[3:]]
    run.main()


if __name__ == '__main__':
    main()
