"""Run a bounded NAC boot diagnostic using QEMU TCG software emulation."""
from pathlib import Path
import argparse
import base64
import gzip
import json
import re
import select
import socket
import subprocess
import time
from frames import read_frame, read_qt_quick_frame, png_bytes
from hmi_report import summarize as summarize_hmi, summarize_display
from qemu_path import qemu_exe

BASE = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=20)
    parser.add_argument('--dtb', type=Path, default=BASE/'images/board-headless.dtb')
    parser.add_argument('--name', default='boot')
    parser.add_argument('--dump-ram', action='store_true')
    parser.add_argument('--rootfs', action='store_true', help='Attach the eMMC filesystem through a disposable SD snapshot')
    parser.add_argument('--commands', type=Path, help='Run this shell script inside the guest diagnostic shell')
    parser.add_argument('--initrd', type=Path, default=BASE/'images/earlyaudio.cpio')
    parser.add_argument('--command-timeout', type=int, help='Host seconds per guest command (default: 10, or 180 for firmware probes)')
    parser.add_argument('--observe-seconds', type=int, default=0, help='Keep collecting serial output for this many host seconds after commands finish')
    parser.add_argument('--ui-probe', action='store_true', help='Probe the native Qt and HMI processes using the prepared diagnostic initramfs')
    parser.add_argument('--render-probe', action='store_true', help='Test software GLES pixels with the isolated Mesa overlay')
    parser.add_argument('--hmi-probe', action='store_true', help='Observe native HMI and framework services beyond the early startup checkpoint')
    parser.add_argument('--hmi-display-probe', action='store_true', help='Launch the native HMI display app with software EGL and collect any frame')
    parser.add_argument('--display-on', action='store_true', help='Simulate the guest product display-on state after the first visible HMI frame')
    args = parser.parse_args()
    if sum((args.ui_probe, args.render_probe, args.hmi_probe, args.hmi_display_probe)) > 1:
        parser.error('Choose one diagnostic mode')
    if args.display_on and not args.hmi_display_probe:
        parser.error('--display-on requires --hmi-display-probe')
    if args.ui_probe or args.hmi_probe:
        args.rootfs = True
        args.initrd = BASE/'images/diagnostic.cpio.gz'
        args.commands = BASE/'tools/enter-guest.sh'
        if not args.initrd.exists():
            parser.error('Run tools/prepare_ui.py first')
        if args.hmi_probe and not args.observe_seconds:
            args.observe_seconds = 60
    if args.render_probe or args.hmi_display_probe:
        args.rootfs = True
        args.initrd = BASE/'images/render.cpio.gz'
        args.commands = BASE/'tools/enter-guest.sh'
        if not args.initrd.exists():
            parser.error('Run tools/prepare_render.py first')
        if args.hmi_display_probe and not args.observe_seconds:
            args.observe_seconds = 150
    if not 1 <= args.seconds <= 300:
        parser.error('seconds must be between 1 and 300')
    if args.command_timeout is None:
        firmware_probe = args.ui_probe or args.render_probe or args.hmi_probe or args.hmi_display_probe
        args.command_timeout = 180 if firmware_probe else 10
    if not 1 <= args.command_timeout <= 300:
        parser.error('command-timeout must be between 1 and 300')
    if not 0 <= args.observe_seconds <= 900:
        parser.error('observe-seconds must be between 0 and 900')
    if not args.name.replace('-', '').replace('_', '').isalnum():
        parser.error('name may contain letters, digits, hyphens and underscores')
    logs = BASE/'logs'
    logs.mkdir(exist_ok=True)
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
        with socket.socket() as console_sock:
            console_sock.bind(('127.0.0.1', 0))
            console_port = console_sock.getsockname()[1]
    serial = logs/f'{args.name}-serial.log'
    command = [str(qemu_exe()),
        '-M', 'sabrelite', '-accel', 'tcg,thread=multi', '-smp', '1', '-m', '1G',
        '-device', 'loader,addr=0x02098000,data=0x349,data-len=4',
        '-display', 'none', '-monitor', 'none', '-S',
        '-qmp', f'tcp:127.0.0.1:{port},server=on,wait=off',
        '-chardev', f'socket,id=console,host=127.0.0.1,port={console_port},server=on,wait=off',
        '-serial', 'chardev:console', '-nic', 'none',
        '-kernel', str(BASE/'images/zImage'), '-dtb', str(args.dtb.resolve()),
        '-initrd', str(args.initrd.resolve()),
        '-append', 'console=ttymxc0,115200 earlyprintk debug ignore_loglevel clk_ignore_unused nowatchdog rdinit=/bin/sh']
    if args.rootfs:
        card = BASE/'images/rootfs-sd.img'
        if not card.exists():
            parser.error('Run prepare.py --rootfs to create images/rootfs-sd.img')
        command.extend(['-drive', f'file={card},if=none,id=nacroot,format=raw,snapshot=on',
                        '-device', 'sd-card,drive=nacroot,bus=sd-bus'])
    report = {'command':command, 'software_emulation':True, 'command_timeout_seconds':args.command_timeout}
    with (logs/f'{args.name}-qemu.log').open('wb') as out:
        process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
        try:
            for _ in range(40):
                try:
                    sock = socket.create_connection(('127.0.0.1', port), timeout=2)
                    break
                except OSError:
                    if process.poll() is not None:
                        raise RuntimeError('QEMU exited; inspect the QEMU log')
                    time.sleep(.25)
            else:
                raise RuntimeError('QMP did not become ready')
            with sock, sock.makefile('rwb') as stream, socket.create_connection(('127.0.0.1', console_port), timeout=2) as terminal:
                report['qmp'] = json.loads(stream.readline())
                def qmp(execute, arguments=None):
                    msg = {'execute':execute}
                    if arguments is not None:
                        msg['arguments'] = arguments
                    stream.write(json.dumps(msg).encode()+b'\n'); stream.flush()
                    while True:
                        response = json.loads(stream.readline())
                        if 'return' in response:
                            return response['return']
                        if 'error' in response:
                            raise RuntimeError(response['error'])
                qmp('qmp_capabilities')
                qmp('cont')
                print(f'Booting ARM guest with TCG software emulation (shell timeout: {args.seconds} seconds).', flush=True)
                console = ''
                serial.write_text('')
                def receive():
                    chunks = []
                    while select.select([terminal], [], [], 0)[0]:
                        data = terminal.recv(65536)
                        if not data:
                            break
                        chunks.append(data)
                    text = b''.join(chunks).decode(errors='replace')
                    with serial.open('a') as transcript:
                        transcript.write(text.replace('\r\n', '\n').replace('\r', ''))
                    return text
                deadline = time.monotonic()+args.seconds
                while time.monotonic() < deadline:
                    console += receive()
                    if re.search(r'(?:^|\n)#(?: |$)', console):
                        break
                    time.sleep(.25)
                if not re.search(r'(?:^|\n)#(?: |$)', console):
                    report['shell_verified'] = False
                    raise SystemExit('Guest shell did not become ready; inspect the serial and QEMU logs')
                # Feed characters at terminal speed so the emulated UART FIFO
                # does not discard the end of long command lines.
                commands = 'echo NAC_TCG_SHELL_OK\n'
                if args.render_probe:
                    commands += 'NAC_GUEST_ENTRY=render.sh\nNAC_ROOTFS_MODE=rw\n'
                if args.hmi_probe:
                    commands += 'NAC_GUEST_ENTRY=hmi-start.sh\n'
                if args.hmi_display_probe:
                    commands += 'NAC_GUEST_ENTRY=hmi-display-start.sh\nNAC_ROOTFS_MODE=rw\n'
                    if args.display_on:
                        commands += 'export NAC_HMI_DISPLAY_ON=1\n'
                if args.commands:
                    commands += args.commands.read_text().replace('\r', '')+'\n'
                def execute_line(line):
                    for char in line+'\n':
                        terminal.sendall(char.encode())
                        time.sleep(.01)
                    response = ''
                    deadline = time.monotonic()+args.command_timeout
                    while time.monotonic() < deadline:
                        response += receive()
                        if re.search(r'(?:^|\n)#(?: |$)', response):
                            break
                        time.sleep(.1)
                    return response
                for line in commands.splitlines():
                    if line.strip():
                        console += execute_line(line)
                if args.observe_seconds:
                    print(f'Observing guest for {args.observe_seconds} host seconds.', flush=True)
                    deadline = time.monotonic()+args.observe_seconds
                    while time.monotonic() < deadline:
                        console += receive()
                        time.sleep(.1)
                if args.hmi_probe:
                    console += execute_line('/mnt/root/bin/busybox chroot /mnt/root /bin/sh /tmp/nac/hmi-collect.sh')
                if args.hmi_display_probe:
                    console += execute_line('/mnt/root/bin/busybox chroot /mnt/root /bin/sh /tmp/nac/hmi-display-collect.sh')
                qmp('stop')
                console += receive()
                serial.write_text(console.replace('\r\n', '\n').replace('\r', ''))
                report['shell_verified'] = '\nNAC_TCG_SHELL_OK\n' in console.replace('\r', '')
                report['rootfs_verified'] = '\nNAC_ROOTFS_OK\n' in console.replace('\r', '')
                if args.ui_probe:
                    report['qt_offscreen_verified'] = '\nQT_PROBE_OK\n' in console.replace('\r', '')
                    report['hmi_master_started'] = 'UIFwkMasterProcess::main Starting' in console
                    report['graphics_probe_complete'] = '\nNAC_GRAPHICS_DIAG_END\n' in console.replace('\r', '')
                    report['rendered_frame_verified'] = False
                if args.hmi_probe or args.hmi_display_probe:
                    report.update(summarize_hmi(console))
                    report['observe_seconds'] = args.observe_seconds
                if args.hmi_display_probe:
                    report.update(summarize_display(console))
                    if args.display_on:
                        report['hmi_display_on_accepted'] = '\nNAC_HMI_DISPLAY_ON_ACCEPTED\n' in console.replace('\r', '')
                    if '\nNAC_HMI_DISPLAY_FIRST_FRAME_BEGIN\n' in console.replace('\r', ''):
                        try:
                            pixels = read_frame(console, 'NAC_HMI_DISPLAY_FIRST_FRAME', 800, 480, compressed=True)
                            frame = logs/f'{args.name}-display-first.png'
                            frame.write_bytes(png_bytes(pixels, 800, 480))
                            report['hmi_display_first_frame_file'] = str(frame)
                        except (ValueError, OSError) as error:
                            report['hmi_display_first_frame_error'] = str(error)
                    if '\nNAC_HMI_DISPLAY_FRAME_BEGIN\n' in console.replace('\r', ''):
                        try:
                            pixels = read_frame(console, 'NAC_HMI_DISPLAY_FRAME', 800, 480, compressed=True)
                            frame = logs/f'{args.name}-display.png'
                            frame.write_bytes(png_bytes(pixels, 800, 480))
                            report['hmi_display_frame_captured'] = True
                            rgb = pixels[len(b'P6\n800 480\n255\n'):]
                            report['hmi_display_frame_uniform'] = rgb == rgb[:3] * (800 * 480)
                            report['frame_kind'] = 'native_display_app_surface'
                            report['frame_file'] = str(frame)
                        except (ValueError, OSError, EOFError) as error:
                            report['frame_error'] = str(error)
                    series_files, series_errors = [], {}
                    for index in sorted(set(re.findall(r'\nNAC_SERIES_([a-z0-9]+_\d{2})_FRAME_BEGIN\n', console.replace('\r', '')))):
                        try:
                            pixels = read_frame(console, f'NAC_SERIES_{index}_FRAME', 800, 480, compressed=True)
                            frame = logs/f'{args.name}-{index.replace("_", "-")}.png'
                            frame.write_bytes(png_bytes(pixels, 800, 480))
                            series_files.append(str(frame))
                        except (ValueError, OSError, EOFError) as error:
                            series_errors[index] = str(error)
                    bundle_match = re.search(r'\nNAC_BUNDLE_BEGIN\n([A-Za-z0-9+/=\s]+?)\nNAC_BUNDLE_END', console.replace('\r', ''))
                    if bundle_match:
                        try:
                            data = base64.b64decode(''.join(bundle_match[1].split()), validate=True)
                            gzip.decompress(data)
                            (logs/f'{args.name}-bundle.tar.gz').write_bytes(data)
                            report['log_bundle_file'] = str(logs/f'{args.name}-bundle.tar.gz')
                        except (ValueError, OSError, EOFError) as error:
                            report['log_bundle_error'] = str(error)
                    if series_files or series_errors:
                        report['hmi_display_series_files'] = series_files
                    if series_errors:
                        report['hmi_display_series_errors'] = series_errors
                if args.render_probe:
                    report['software_gles_verified'] = '\nNAC_SOFTWARE_GLES_OK\n' in console.replace('\r', '')
                    report['graphics_probe_complete'] = '\nNAC_RENDER_DIAG_END\n' in console.replace('\r', '')
                    report['rendered_frame_verified'] = False
                    report['hmi_frame_verified'] = False
                    report['qt_software_paint_verified'] = '\nNAC_QT_SOFTWARE_PAINT_OK\n' in console.replace('\r', '')
                    try:
                        pixels = read_frame(console, 'NAC_FRAME', 16, 16)
                        (logs/f'{args.name}-gles-frame.ppm').write_bytes(pixels)
                        report['gles_frame_verified'] = report['software_gles_verified']
                        qt_pixels = read_frame(console, 'NAC_QT_FRAME', 800, 480, compressed=True)
                        frame = logs/f'{args.name}-frame.png'
                        frame.write_bytes(png_bytes(qt_pixels, 800, 480))
                        report['rendered_frame_verified'] = report['qt_software_paint_verified']
                        report['frame_kind'] = 'qt_paint_test_scene'
                        report['frame_file'] = str(frame)
                        if '\nNAC_SWAP_CAPTURE_PROBE\n' in console.replace('\r', ''):
                            report['swap_capture_verified'] = False
                            swap_pixels = read_frame(console, 'NAC_SWAP_FRAME', 800, 480, compressed=True)
                            report['swap_capture_verified'] = (swap_pixels == qt_pixels and
                                                               '\nNAC_EGL_SWAP_CAPTURE_OK\n' in console.replace('\r', '') and
                                                               '\nNAC_EGL_CAPTURE_STATE_OK\n' in console.replace('\r', ''))
                    except (ValueError, OSError, EOFError) as error:
                        report['frame_error'] = str(error)
                    if '\nNAC_QT_QUICK_PROBE\n' in console.replace('\r', ''):
                        report['qt_quick_frame_verified'] = False
                        try:
                            pixels = read_qt_quick_frame(console)
                            frame = logs/f'{args.name}-qt-quick.png'
                            frame.write_bytes(png_bytes(pixels, 800, 480))
                            report['qt_quick_frame_file'] = str(frame)
                            if '\nQT_QUICK_PROBE_STATUS=0\n' not in console.replace('\r', ''):
                                raise ValueError('Qt Quick probe did not exit successfully')
                            report['qt_quick_frame_verified'] = True
                        except (ValueError, OSError) as error:
                            report['qt_quick_frame_error'] = str(error)
                report['registers'] = qmp('human-monitor-command', {'command-line':'info registers'})
                if args.dump_ram:
                    path = str(logs/f'{args.name}-ram.bin').replace('\\', '/')
                    qmp('human-monitor-command', {'command-line':f'pmemsave 0x10400000 0x1000000 "{path}"'})
                    from kmsg import extract
                    dump = logs/f'{args.name}-ram.bin'
                    if dump.exists():
                        (logs/f'{args.name}-kernel.log').write_text(extract(dump.read_bytes()))
                qmp('quit')
        finally:
            if process.poll() is None:
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.terminate()
                    process.wait(timeout=5)
            report['exit_code'] = process.returncode
            (logs/f'{args.name}.json').write_text(json.dumps(report, indent=2)+'\n')
    visible_log = re.sub(r'(NAC_(?:QT_|QT_QUICK_|SWAP_|HMI_DISPLAY_|HMI_DISPLAY_FIRST_|SERIES_[a-z0-9]+_\d{2}_)?FRAME|NAC_BUNDLE)_BEGIN\n.*?\n\1_END',
                         r'\1: [frame payload saved in serial log]',
                         serial.read_text(errors='replace'), flags=re.DOTALL)
    print(visible_log[-1800:])
    print(f'Diagnostics saved to {logs/args.name}.json')
    if report.get('frame_file'):
        print(f'Captured frame saved to {report["frame_file"]}')
    if report.get('qt_quick_frame_file'):
        print(f'Qt Quick frame saved to {report["qt_quick_frame_file"]}')
    if report.get('hmi_display_first_frame_file'):
        print(f'First distinct HMI frame saved to {report["hmi_display_first_frame_file"]}')
    for frame in report.get('hmi_display_series_files', []):
        print(f'HMI frame series: {frame}')
    if args.hmi_probe:
        print('Native HMI observation: '+json.dumps({key: report[key] for key in (
            'hmi_master_alive', 'native_nsm_on_bus', 'native_framework_on_bus',
            'hmi_settings_shared_memory_created', 'native_hmi_on_bus',
            'hmi_bus_ping_verified', 'hmi_frame_verified')}))
    if args.hmi_display_probe:
        print('Native display observation: '+json.dumps({key: report[key] for key in (
            'native_hmi_on_bus', 'hmi_zone_memory_attached', 'hmi_display_launch_observed',
            'hmi_display_egl_surface_created', 'hmi_display_probe_complete',
            'hmi_display_frame_captured', 'hmi_frame_verified')}))
        if report.get('hmi_display_frame_uniform'):
            print('The captured display surface has a single colour.')
    if not report.get('shell_verified'):
        raise SystemExit('Shell verification failed; inspect the diagnostic logs')
    if args.ui_probe and not (report.get('qt_offscreen_verified') and report.get('hmi_master_started') and report.get('graphics_probe_complete')):
        raise SystemExit('Native UI diagnostic did not complete successfully; inspect the logs')
    if args.hmi_probe and not (report.get('qt_offscreen_verified') and report.get('hmi_master_started') and report.get('hmi_probe_complete')):
        raise SystemExit('HMI observation did not complete successfully; inspect the logs')
    if args.hmi_display_probe and not (report.get('hmi_display_probe_complete') and report.get('hmi_display_launch_observed')):
        raise SystemExit('Native display launch not observed; inspect the logs and rebuild the render payload if needed')
    if args.display_on and not report['hmi_display_on_accepted']:
        raise SystemExit('Guest display-on transition not confirmed; inspect the native HMI log')
    if args.render_probe and not (report.get('software_gles_verified') and report.get('graphics_probe_complete')
                                  and report.get('rendered_frame_verified') and report.get('swap_capture_verified', True)
                                  and report.get('qt_quick_frame_verified', True)):
        raise SystemExit('Software rendering diagnostic failed; inspect the logs')


if __name__ == '__main__':
    main()
