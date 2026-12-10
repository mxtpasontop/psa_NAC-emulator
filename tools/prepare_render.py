"""Prepare an isolated, checksum-pinned Mesa software renderer for ARM."""
from pathlib import Path
import argparse
import io
import json
import posixpath
import shutil
import tarfile
import tempfile

from prepare import decrypt
from prepare_ui import BASE, fetch, run
import sys


def prepare_pixel_startup():
    firmware = BASE.parent/'SWL/001315031692686757/Firmware/AUTO/Universes'
    key = BASE/'upstream/psa-nac-firmware-reverse-engineering/Firmware_Keys/WAVE4/44.07.33-32-r0.key'
    openssl = shutil.which('openssl') or 'C:/Program Files/Git/usr/bin/openssl.exe'
    if not Path(openssl).is_file() and not shutil.which(openssl) and (BASE/'guest/assets/pixel-startup.tar.gz').is_file():
        print('OpenSSL not found; reusing the previously prepared Pixel startup images', flush=True)
        return
    prefix = 'media/datastore/ui/HMIResources/Universes/Pixel/assets/images/'
    images = {}
    links = {}
    # The update splits a single compressed archive across four encrypted files.
    with tempfile.TemporaryDirectory(dir=BASE/'images') as temporary:
        scratch = Path(temporary)
        archive_path = scratch/'pixel.tar.gz'
        part = scratch/'part'
        with archive_path.open('wb') as out:
            for suffix in ('', '01', '02', '03'):
                decrypt(firmware/f'ui-pixel-wvga.tar.gz{suffix}', part, key, openssl)
                with part.open('rb') as current:
                    shutil.copyfileobj(current, out)
        with tarfile.open(archive_path, 'r|gz') as archive:
            for item in archive:
                name = item.name.removeprefix('./')
                if not name.startswith(prefix):
                    continue
                parent, _, filename = name.removeprefix(prefix).partition('/')
                is_welcome = parent == 'animation' and filename in (
                    'Starting.png', 'Welcome_Screen.png', 'Welcome_Screen_BEV.png')
                is_background = parent.startswith('ambiance_') and filename == 'FOND_trame.png'
                if not (is_welcome or is_background):
                    continue
                if item.isfile():
                    images[name] = archive.extractfile(item).read()
                elif item.islnk():
                    links[name] = item.linkname.removeprefix('./')
        for name, target in links.items():
            if target not in images:
                raise ValueError(f'Pixel startup image link target missing: {target}')
            images[name] = images[target]
        if prefix+'animation/Welcome_Screen.png' not in images:
            raise ValueError('Pixel welcome image missing from the Wave 4 archive')
        target = BASE/'guest/assets/pixel-startup.tar.gz'
        packaged = scratch/'startup.tar.gz'
        with tarfile.open(packaged, 'w:gz') as archive:
            for name, data in sorted(images.items()):
                member = tarfile.TarInfo(name)
                member.size = len(data)
                member.mode = 0o644
                archive.addfile(member, io.BytesIO(data))
        packaged.replace(target)
    print(f'Prepared {len(images)} original Pixel startup images', flush=True)


PIXEL_PREFIX = 'media/datastore/ui/HMIResources/Universes/Pixel/'


def pixel_universe_archive():
    """Decrypt and join the four-part Pixel WVGA universe archive once (images/pixel-ui)."""
    from smime_decrypt import decrypt_file
    firmware = BASE.parent/'SWL/001315031692686757/Firmware/AUTO/Universes'
    key = BASE/'upstream/psa-nac-firmware-reverse-engineering/Firmware_Keys/WAVE4/44.07.33-32-r0.key'
    target = BASE/'images/pixel-ui/ui-pixel-wvga.tar.gz'
    if target.is_file():
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=BASE/'images') as temporary:
        joined = Path(temporary)/'joined.tar.gz'
        part = Path(temporary)/'part'
        with joined.open('wb') as out:
            for suffix in ('', '01', '02', '03'):
                decrypt_file(firmware/f'ui-pixel-wvga.tar.gz{suffix}', key, part)
                with part.open('rb') as current:
                    shutil.copyfileobj(current, out)
        joined.replace(target)
    return target


def prepare_pixel_universe(carline='carline_1'):
    """Package the Pixel universe images the HMI image providers read (icons,
    ambiances and the active carline), resolving tar hard links."""
    archive_path = pixel_universe_archive()
    def wanted(name):
        if not name.startswith(PIXEL_PREFIX):
            return False
        rest = name[len(PIXEL_PREFIX):]
        return not rest.startswith('projects/') or rest.startswith(f'projects/{carline}/')
    links = {}
    with tarfile.open(archive_path, 'r|gz') as archive:
        for item in archive:
            name = item.name.removeprefix('./')
            if wanted(name) and item.islnk():
                links[name] = item.linkname.removeprefix('./')
    needed = set(links.values())
    files = {}
    with tarfile.open(archive_path, 'r|gz') as archive:
        for item in archive:
            name = item.name.removeprefix('./')
            if item.isfile() and (wanted(name) or name in needed):
                files[name] = archive.extractfile(item).read()
    # Keep hard links (the guest unpacks into RAM). A link whose target lies in
    # an excluded carline folder is stored once as a file; later links to the
    # same target point at that copy.
    regular = {name: data for name, data in files.items() if wanted(name)}
    link_members = {}
    materialized = {}
    for name, target in sorted(links.items()):
        if target not in files:
            raise ValueError(f'Pixel universe link target missing: {target}')
        if target in regular:
            link_members[name] = target
        elif target in materialized:
            link_members[name] = materialized[target]
        else:
            materialized[target] = name
            regular[name] = files[target]
    packaged = BASE/'guest/assets/pixel-universe.tar.gz'
    with tempfile.TemporaryDirectory(dir=BASE/'images') as temporary:
        staging = Path(temporary)/'universe.tar.gz'
        with tarfile.open(staging, 'w:gz', compresslevel=6, format=tarfile.GNU_FORMAT) as archive:
            for name, data in sorted(regular.items()):
                member = tarfile.TarInfo('./'+name)
                member.size = len(data)
                member.mode = 0o644
                archive.addfile(member, io.BytesIO(data))
            for name, target in sorted(link_members.items()):
                member = tarfile.TarInfo('./'+name)
                member.type = tarfile.LNKTYPE
                member.linkname = './'+target
                member.mode = 0o644
                archive.addfile(member)
        staging.replace(packaged)
    size = sum(len(data) for data in regular.values())
    print(f'Prepared {len(regular)} Pixel universe files and {len(link_members)} links '
          f'({size:,} bytes unpacked, {packaged.stat().st_size:,} bytes packed)', flush=True)


def data_archive(package):
    if not package.startswith(b'!<arch>\n'):
        raise ValueError('Invalid Debian ar archive')
    pos = 8
    while pos+60 <= len(package):
        header = package[pos:pos+60]
        size = int(header[48:58])
        if header[58:60] != b'`\n' or size < 0:
            raise ValueError('Invalid Debian archive member header')
        name = header[:16].decode().strip().rstrip('/')
        if pos+60+size > len(package):
            raise ValueError('Truncated Debian archive member')
        if name.startswith('data.tar'):
            return tarfile.open(fileobj=io.BytesIO(package[pos+60:pos+60+size]))
        pos += 60+size+(size%2)
    raise ValueError('Debian package has no data archive')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--pixel-startup', action='store_true', help='Include the local Peugeot Pixel startup images')
    parser.add_argument('--pixel-universe', action='store_true',
                        help='Include the full Pixel universe icons and ambiances (needed for icon buttons such as Back)')
    parser.add_argument('--assets-only', action='store_true', help='Only prepare the requested Pixel assets')
    args = parser.parse_args()
    if args.assets_only:
        if args.pixel_startup:
            prepare_pixel_startup()
        if args.pixel_universe:
            prepare_pixel_universe()
        return
    if not (BASE/'guest/qt-probe').is_file():
        raise SystemExit('Run tools/prepare_ui.py first to prepare the toolchain and native diagnostics')
    packages = json.loads((BASE/'tools/render-packages.json').read_text())
    entries = {}
    copyrights = {}
    doc_links = {}
    notices = BASE/'guest/mesa/licenses'
    notices.mkdir(parents=True, exist_ok=True)
    for package in packages:
        file = fetch('https://archive.debian.org/debian/'+package['Filename'],
                     Path(package['Filename']).name, package['SHA256'])
        print('Preparing', package['Package'], package['Version'], flush=True)
        with data_archive(file.read_bytes()) as archive:
            for member in archive:
                name = member.name.removeprefix('./')
                if name.startswith('/') or '..' in name.split('/'):
                    raise ValueError('Unexpected package path')
                if name.endswith('/copyright') and (member.isfile() or member.islnk()):
                    copyrights[name] = archive.extractfile(member).read()
                if name.startswith('usr/share/doc/') and member.issym():
                    doc_links[name] = (member.linkname.lstrip('/') if member.linkname.startswith('/') else
                                       posixpath.normpath(posixpath.join(posixpath.dirname(name),member.linkname)))
                if member.isfile() and (name in ('usr/bin/Xvfb', 'usr/bin/xkbcomp') or
                                        name.startswith('usr/share/X11/xkb/')):
                    target = BASE/'guest/mesa'/name.removeprefix('usr/')
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(archive.extractfile(member).read())
                if '.so' not in posixpath.basename(name):
                    continue
                if member.isfile() or member.islnk():
                    entries[name] = archive.extractfile(member).read()
                elif member.issym():
                    target = member.linkname
                    entries[name] = (target.lstrip('/') if target.startswith('/') else
                                     posixpath.normpath(posixpath.join(posixpath.dirname(name), target)))
    for package in packages:
        name = 'usr/share/doc/'+package['Package']+'/copyright'
        for _ in range(32):
            if name in copyrights:
                (notices/(package['Package']+'.txt')).write_bytes(copyrights[name])
                break
            for prefix, target in doc_links.items():
                if name == prefix or name.startswith(prefix+'/'):
                    name = target+name[len(prefix):]
                    break
            else:
                raise ValueError('Missing package copyright notice: '+package['Package'])
        else:
            raise ValueError('Cyclic package documentation link')
    def resolve(name, seen=None):
        seen = set() if seen is None else seen
        if name in seen or name not in entries:
            raise ValueError('Unresolved package library link: '+name)
        seen.add(name)
        value = entries[name]
        return value if isinstance(value, bytes) else resolve(value, seen)
    count = 0
    for name in entries:
        filename = posixpath.basename(name)
        if filename.endswith('_dri.so') and filename != 'swrast_dri.so':
            continue
        directory = BASE/'guest/mesa'/('dri' if filename.endswith('_dri.so') else 'lib')
        directory.mkdir(exist_ok=True)
        data = resolve(name)
        target = directory/filename
        if target.exists() and target.read_bytes() != data:
            raise ValueError('Conflicting library basename: '+filename)
        target.write_bytes(data)
        count += 1
    print(f'Prepared {count} library names; OEM libc remains in use')
    if args.pixel_startup:
        prepare_pixel_startup()
    if args.pixel_universe:
        prepare_pixel_universe()
    run(sys.executable, BASE/'tools/dtb.py', BASE/'images/board-245f4.dtb', BASE/'images/board-headless.dtb')
    run(sys.executable, BASE/'tools/build_guest.py')
    excludes = [] if args.pixel_startup else ['--exclude', 'assets/pixel-startup.tar.gz']
    if not args.pixel_universe:
        excludes += ['--exclude', 'assets/pixel-universe.tar.gz']
    run(sys.executable, BASE/'tools/pack_initrd.py', BASE/'guest', BASE/'images/render.cpio.gz', *excludes)


if __name__ == '__main__':
    main()
