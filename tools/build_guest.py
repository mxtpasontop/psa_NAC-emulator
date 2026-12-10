"""Build ARM diagnostic helpers against the original firmware's libc ABI."""
from pathlib import Path
import os
import subprocess

BASE = Path(__file__).resolve().parents[1]


def main():
    zig = BASE/'tools/zig/zig-x86_64-windows-0.14.1/zig.exe'
    if not zig.is_file():
        raise SystemExit('The pinned Zig 0.14.1 Windows toolchain is required under tools/zig')
    flags = [str(zig), 'cc', '-target', 'arm-linux.3.10.0-gnueabihf.2.18',
             '-mcpu=cortex_a9', '-Os', '-fno-stack-protector', '-nostdlib',
             '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-fPIC', '-c']
    guest = BASE/'guest'
    (guest/'logger').mkdir(exist_ok=True)
    objects = BASE/'tools/build'
    objects.mkdir(exist_ok=True)
    executables = [('qt_probe', 'qt-probe'), ('egl_probe', 'egl-probe'),
                   ('qt_render_probe', 'qt-render-probe'), ('qt_quick_probe', 'qt-quick-probe'),
                   ('touchd', 'nac-touchd'), ('unitd', 'nac-unitd'), ('fbcompd', 'nac-fbcompd'),
                   ('key', 'nac-key'), ('sensord', 'nac-sensord'), ('radiod', 'nac-radiod')]
    for source in ['console_logger', 'egl_bridge', 'qt_log_keep', 'master_timing', *(source for source, _ in executables)]:
        subprocess.run(flags+['-o', str(objects/(source+'.o')),
                             str(BASE/'guest-src'/(source+'.c'))], check=True)
    linker = BASE/'tools/binutils/ucrt64/bin/arm-none-eabi-ld.exe'
    env = dict(os.environ)
    env['PATH'] = str(BASE/'tools/qemu')+os.pathsep+env.get('PATH', '')
    link = [str(linker), '--hash-style=both', '--allow-shlib-undefined', '-z', 'now', '-s']
    subprocess.run(link+['-shared', '-o', str(guest/'logger/libConsoleBackend.so'),
                         str(objects/'console_logger.o')], check=True, env=env)
    libs = BASE/'inspection/graphics/lib'
    # The bridge is preloaded into every child process (including /bin/sh), so it
    # must carry its own libc/libdl dependencies: -z now resolves dladdr at load.
    subprocess.run(link+['-shared', '-o', str(guest/'libNacEglBridge.so'), str(objects/'egl_bridge.o'),
                         str(libs/'libc-2.18.so'), str(libs/'libdl-2.18.so')], check=True, env=env)
    subprocess.run(link+['-shared', '-o', str(guest/'libNacQtLogKeep.so'), str(objects/'qt_log_keep.o'),
                         str(libs/'libc-2.18.so'), str(libs/'libdl-2.18.so')], check=True, env=env)
    subprocess.run(link+['-shared', '-o', str(guest/'libNacMasterTiming.so'), str(objects/'master_timing.o'),
                         str(libs/'libc-2.18.so'), str(libs/'libdl-2.18.so')], check=True, env=env)
    for source, binary in executables:
        subprocess.run([*link, '-e', '_start', '-Ttext-segment=0x10000',
                    '--dynamic-linker', '/lib/ld-linux-armhf.so.3',
                    '-o', str(guest/binary), str(objects/(source+'.o')),
                    str(libs/'libc-2.18.so'), str(libs/'libdl-2.18.so')], check=True, env=env)
    print('Built ARM diagnostic helpers against firmware libc')


if __name__ == '__main__':
    main()
