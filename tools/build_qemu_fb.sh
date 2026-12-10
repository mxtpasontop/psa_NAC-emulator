#!/bin/bash
# Build the LCDIF-patched QEMU (patches/qemu-11.1.0-imx6-lcdif.patch) into
# tools/qemu-fb. Run from the project root in the portable MSYS2 UCRT64 shell:
#   $env:MSYSTEM='UCRT64'; $env:CHERE_INVOKING='1'
#   .\tools\msys64\usr\bin\bash.exe -lc 'tools/build_qemu_fb.sh'
# The project path is long: QEMU's configure builds a Python wheel whose temp
# paths exceed Windows' 260-character limit. Map the project to a drive letter
# (subst N: <project>, run from /n) and point TMP/TEMP/TMPDIR at a short real
# directory such as %LOCALAPPDATA%\Temp\nq (Python resolves subst drives).
# Needs tools/downloads/qemu-11.1.0.tar(.xz) from download.qemu.org and the
# UCRT64 packages: toolchain python meson ninja pkgconf glib2 pixman SDL2 gtk3
# libslirp python-distlib, plus base-devel and git.
set -euo pipefail
root=$(pwd)
source_dir=tools/build/qemu-src
if [ ! -f "$source_dir/configure" ]; then
    archive=tools/downloads/qemu-11.1.0.tar
    [ -f "$archive" ] || xz -dk tools/downloads/qemu-11.1.0.tar.xz
    mkdir -p "$source_dir"
    # Symlinks inside roms/ and tests/ fail on Windows; the build does not use them.
    tar -xf "$archive" -C "$source_dir" --strip-components=1 || true
    (cd "$source_dir" && patch -p1 < "$root/patches/qemu-11.1.0-imx6-lcdif.patch")
fi
cd "$source_dir"
# configure's last step symlinks installed files into build/qemu-bundle (for
# running from the build tree), which fails on Windows without Developer Mode.
# tools/qemu-fb is assembled below instead, so skip it (build-tree only).
if ! grep -q 'NAC: qemu-bundle unused' scripts/symlink-install-tree.py; then
    sed -i 's/^import sys$/import sys\nsys.exit(0)  # NAC: qemu-bundle unused/' scripts/symlink-install-tree.py
fi
mkdir -p build
cd build
if [ ! -f build.ninja ]; then
    ../configure --target-list=arm-softmmu --enable-sdl --enable-gtk --enable-slirp \
        --disable-docs --disable-werror --disable-tools --disable-guest-agent --disable-plugins
fi
ninja -j"${JOBS:-8}" qemu-system-arm.exe
out="$root/tools/qemu-fb"
mkdir -p "$out"
cp qemu-system-arm.exe "$out/"
# Bundle the UCRT64 DLLs it loads, so it runs outside the MSYS2 shell.
# ntldd -R walks the whole dependency tree (ldd misses indirect DLLs).
command -v ntldd >/dev/null || pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-ntldd
ntldd -R qemu-system-arm.exe | tr '\\\\' '/' | grep -i '/ucrt64/bin/' | sed -E 's/.*=> *//; s/ \(0x[0-9a-f]+\)//' | sort -u |
    while read -r dll; do cp -u "$(cygpath -u "$dll")" "$out/"; done
# MSYS2's SDL2 is sdl2-compat, which loads SDL3.dll at runtime (not an import).
for dll in /ucrt64/bin/SDL3.dll; do [ -f "$dll" ] && cp -u "$dll" "$out/"; done
# GTK/GDK runtime data for the window backends.
mkdir -p "$out/lib" "$out/share"
cp -ru /ucrt64/lib/gdk-pixbuf-2.0 "$out/lib/" 2>/dev/null || true
cp -ru /ucrt64/share/glib-2.0 "$out/share/" 2>/dev/null || true
cp -ru /ucrt64/share/icons "$out/share/" 2>/dev/null || true
# Firmware blobs sabrelite needs none of; keep the keymaps for the GTK/SDL UI.
mkdir -p "$out/share/qemu"
cp -ru ../pc-bios/keymaps "$out/share/qemu/" 2>/dev/null || true
"$out/qemu-system-arm.exe" --version
echo NAC_QEMU_FB_BUILT
