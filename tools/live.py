"""Interactive live session: boot the native HMI and drive it with touch from a browser.

Boots the guest like `run.py --hmi-display-probe --display-on` with an overlay
(default guest/overlays/main-screen) plus the live and unitd flags:

- Every native window renders to its own surface (guest-src/egl_bridge.c) and
  is streamed over the serial console with its position, size, zone and
  visibility. This script composites the windows the way the unit's compositor
  stacks zones: by zone, then priority, then the most recently shown.
- Each native app reads its own virtual touchscreen (guest-src/touchd.c). A
  press goes to the topmost window that is not transparent at the point, in
  that window's own coordinates.
- nac-unitd answers the framework's systemd StartUnit requests, so soft keys
  that open another application start it (guest/unit-start.sh).

The screen opens in a desktop window (tools/screen_window.py, Windows only);
mouse clicks and drags become touches and closing the window ends the session.
The printed http://127.0.0.1 page offers the same screen plus per-window
layers and logs. Everything runs locally; the HTTP server listens on 127.0.0.1.

Usage: python tools/live.py [--overlay DIR] [--port 8765] [--name live] [--no-window]
"""
from pathlib import Path
import argparse
import base64
import gzip
import io
import json
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_initrd import pack  # noqa: E402

BASE = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 800, 480
# Native logs the page always offers (/tmp/nac-hmi-<name>.log in the guest;
# "units" is the systemd stand-in). Apps that present windows are added.
LOGS = ['display', 'master', 'framework', 'units', 'keys']
# Hardware keys (guest/live.sh "k", guest-src/key.c): descriptor 0x10000 |
# flux<<8 | press for the master's input commands, short press unless noted.
KEYS = {'Menu': 108549,         # INFO_SOFT_KEY_OPEN_CAROUSEL_APPLICATION: home menu
        'Radio-Media': 66309,   # INFO_FMUX_MEDIA
        'Navigation': 65797,    # INFO_FMUX_NAV
        'Telephone': 103173,    # INFO_SOFT_KEY_PHONE_MENU
        'Settings': 105989,     # INFO_SOFT_KEY_SETTINGS_MENU
        'Apps': 106757,         # INFO_SOFT_KEY_INTERNET_MENU (connected apps)
        'Driving': 66053,       # INFO_FMUX_DRIVE
        'Climate': 65541}       # INFO_FMUX_CLIMATE
NAME = re.compile(r'[a-z]{1,24}')
PROMPT = re.compile(r'(?:^|\n)#(?: |$)')
BEGIN = re.compile(r'NAC_LIVE_(?:BEGIN ([a-z]{1,24})\.(\d{1,6})|FILE_BEGIN ([a-z]{1,24}))\n')
END = '\nNAC_LIVE_END'
FILE_END = '\nNAC_LIVE_FILE_END'


def rgba_png(rgba, width=WIDTH, height=HEIGHT):
    def chunk(kind, data):
        return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
    stride = width*4
    rows = b''.join(b'\0'+rgba[y*stride:(y+1)*stride] for y in range(height))
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0))+
            chunk(b'IDAT', zlib.compress(rows, 1))+chunk(b'IEND', b''))


def parse_window(data):
    """Decode one EGL bridge window file: 'NACW1 x y w h visible zone priority order' + RGBA."""
    newline = data.find(b'\n', 0, 160)
    if newline < 0:
        return None
    fields = data[:newline].split()
    if len(fields) != 9 or fields[0] != b'NACW1':
        return None
    try:
        x, y, width, height, visible, zone, priority, order = (int(field) for field in fields[1:])
    except ValueError:
        return None
    pixels = data[newline+1:]
    if not (0 <= width <= WIDTH and 0 <= height <= HEIGHT and visible in (0, 1)):
        return None
    if len(pixels) != (width*height*4 if visible else 0):
        return None
    return {'x': x, 'y': y, 'w': width, 'h': height, 'visible': bool(visible),
            'zone': zone, 'priority': priority, 'order': order, 'rgba': pixels}


def composite(layers):
    """Stack layers (bottom to top) over black. Qt renders premultiplied alpha."""
    out = bytearray(b'\0\0\0\xff'*(WIDTH*HEIGHT))
    for layer in layers:
        x0, y0, width, rgba = layer['x'], layer['y'], layer['w'], layer['rgba']
        start, stop = max(0, -x0), min(width, WIDTH-x0)
        if start >= stop:
            continue
        for row in range(layer['h']):
            y = y0+row
            if not 0 <= y < HEIGHT:
                continue
            source = rgba[(row*width+start)*4:(row*width+stop)*4]
            target = (y*WIDTH+x0+start)*4
            alpha = source[3::4]
            if alpha.count(255) == len(alpha):
                out[target:target+len(source)] = source
                continue
            if alpha.count(0) == len(alpha):
                continue
            for i in range(0, len(source), 4):
                a = source[i+3]
                if a == 255:
                    out[target+i:target+i+4] = source[i:i+4]
                elif a:
                    keep = 255-a
                    for c in range(3):
                        out[target+i+c] = min(255, source[i+c]+(out[target+i+c]*keep+127)//255)
    return bytes(out)


class Session:
    def __init__(self, log):
        self.lock = threading.Lock()
        self.layers = {}      # "app.id" -> window state and pixels
        self.sequence = 0     # tie-break for stacking: when a layer was last shown
        self.version = 0
        self.cache = {}       # (version, hidden) -> composite PNG
        self.rgba_cache = (-1, None)  # (version, composite RGBA) for the desktop window
        self.phase = 'starting QEMU'
        self.log = log
        self.text = ''        # console text not yet parsed
        self.recent = []      # recent non-frame console lines
        self.terminal = None
        self.send_lock = threading.Lock()
        self.gesture = None   # layer receiving the current touch

    # ---- serial console -------------------------------------------------
    def feed(self, data):
        text = data.replace('\r\n', '\n').replace('\r', '')
        with self.lock:
            self.text += text
            while True:
                match = BEGIN.search(self.text)
                if not match:
                    break
                marker = FILE_END if match[3] else END
                end = self.text.find(marker, match.end()-1)
                if end < 0:
                    self._note(self.text[:match.start()])
                    self.text = self.text[match.start():]
                    return
                self._note(self.text[:match.start()])
                payload = self.text[match.end():end]
                self.text = self.text[end+len(marker):]
                if match[3]:
                    self._file(match[3], payload)
                else:
                    self._window(match[1], int(match[2]), payload)
            # Keep a partial trailing line for the next chunk.
            cut = self.text.rfind('\n')
            if cut >= 0 and 'NAC_LIVE_BEGIN' not in self.text[cut:]:
                self._note(self.text[:cut+1])
                self.text = self.text[cut+1:]

    def _note(self, text):
        if not text:
            return
        with self.log.open('a', encoding='utf-8', errors='replace') as out:
            out.write(text)
        lines = [line for line in text.split('\n') if line.strip()]
        self.recent = (self.recent+lines)[-200:]

    def file_path(self, app):
        return self.log.with_name(f"{self.log.stem.removesuffix('-serial')}-guest-{app}.log")

    def _file(self, app, payload):
        """Save a whole guest log sent with "f <app>"."""
        try:
            data = gzip.decompress(base64.b64decode(''.join(payload.split()), validate=True))
        except (ValueError, OSError, EOFError, zlib.error):
            self._note(f'NAC_LIVE_FILE_CORRUPT {app}\n')
            return
        path = self.file_path(app)
        path.write_bytes(data)
        self._note(f'NAC_LIVE_FILE_SAVED {path.name} ({len(data)} bytes)\n')

    def _window(self, app, number, payload):
        try:
            data = base64.b64decode(''.join(payload.split()), validate=True)
            with gzip.GzipFile(fileobj=io.BytesIO(data)) as stream:
                window = parse_window(stream.read(WIDTH*HEIGHT*4+256))
        except (ValueError, OSError, EOFError, zlib.error):
            return
        if not window:
            return
        key = f'{app}.{number}'
        previous = self.layers.get(key)
        window.update(key=key, app=app, id=number,
                      frames=(previous['frames'] if previous else 0)+(1 if window['visible'] else 0))
        if window['visible'] and not (previous and previous['visible']):
            self.sequence += 1
            window['shown'] = self.sequence
        else:
            window['shown'] = previous['shown'] if previous else 0
        if not window['visible'] and previous:
            window['rgba'] = previous['rgba']  # keep the last picture for the layer list
        self.layers[key] = window
        self.version += 1
        self.cache.clear()

    def stack(self, hidden=()):
        """Visible layers, bottom to top, as the compositor orders zones."""
        with self.lock:
            layers = [layer for layer in self.layers.values()
                      if layer['visible'] and layer['key'] not in hidden and layer['w'] and layer['h']]
        return sorted(layers, key=lambda layer: (layer['zone'], layer['priority'], layer['order'], layer['shown']))

    def composite_rgba(self):
        version = self.version
        if self.rgba_cache[0] != version:
            self.rgba_cache = (version, composite(self.stack()))
        return self.rgba_cache[1]

    def composite_png(self, hidden=()):
        key = (self.version, tuple(sorted(hidden)))
        if key not in self.cache:
            self.cache = {key: rgba_png(composite(self.stack(hidden)))}
        return self.cache[key]

    def layer_png(self, key):
        with self.lock:
            layer = self.layers.get(key)
        if not layer or not layer['w'] or not layer['h'] or not layer['rgba']:
            return None
        return rgba_png(layer['rgba'], layer['w'], layer['h'])

    def state(self):
        with self.lock:
            layers = [{name: value for name, value in layer.items() if name != 'rgba'}
                      for layer in self.layers.values()]
            apps = sorted({layer['app'] for layer in layers})
            return {'version': self.version, 'phase': self.phase, 'layers': layers,
                    'apps': apps, 'logs': sorted(set(LOGS) | set(apps)), 'keys': list(KEYS),
                    'log': self.recent[-80:]}

    # ---- touch -------------------------------------------------------------
    def target(self, x, y, hidden=(), app=None):
        """Topmost layer under (x, y) that is not transparent there (of one app, if given)."""
        fallback = None
        for layer in reversed(self.stack(hidden)):
            if app and layer['app'] != app:
                continue
            local_x, local_y = x-layer['x'], y-layer['y']
            if not (0 <= local_x < layer['w'] and 0 <= local_y < layer['h']):
                continue
            if layer['rgba'][(local_y*layer['w']+local_x)*4+3] > 0:
                return layer
            fallback = fallback or layer
        return fallback

    def send(self, line):
        with self.send_lock:
            if not self.terminal:
                return False
            # Terminal pace, as in run.py: the emulated UART FIFO drops bursts.
            for char in line+'\n':
                self.terminal.sendall(char.encode())
                time.sleep(.01)
            return True

    def touch(self, kind, x, y, target='auto', hidden=()):
        """Returns (layer key or None, sent). Coordinates are screen pixels."""
        x = min(max(int(x), 0), WIDTH-1)
        y = min(max(int(y), 0), HEIGHT-1)
        if kind == 'd':
            self.gesture = self.target(x, y, hidden, None if target == 'auto' else target)
            if not self.gesture:
                return None, False
            if not self.send(f"w {self.gesture['app']} {self.gesture['id']}"):
                return self.gesture['key'], False
        layer = self.gesture
        if not layer:
            return None, False
        if kind == 'u':
            self.gesture = None
            return layer['key'], self.send(f"u {layer['app']}")
        local_x = min(max(x-layer['x'], 0), layer['w']-1)
        local_y = min(max(y-layer['y'], 0), layer['h']-1)
        return layer['key'], self.send(f"{kind} {layer['app']} {local_x} {local_y}")


PAGE = """<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>NAC live</title>
<style>
body{background:#111;color:#ddd;font:14px sans-serif;margin:16px}
#screen{width:800px;height:480px;background:#000;cursor:crosshair;user-select:none;display:block}
#bar,#layers{margin:10px 0;display:flex;gap:14px;flex-wrap:wrap;align-items:center}
#layers label{font-size:12px;color:#aaa}
pre{background:#000;padding:8px;width:784px;height:180px;overflow:auto;font-size:11px;color:#9a9}
</style></head><body>
<div id="bar"><b>NAC live</b><span id="phase"></span>
<label>Touch target <select id="target"><option value="auto">auto (topmost)</option></select></label>
<span id="keys">Keys:</span> <span id="logs">Log:</span><span id="last"></span></div>
<img id="screen" alt="" draggable="false">
<div id="layers"></div>
<pre id="log"></pre>
<script>
let version=-1,down=false,lastMove=0;const hidden=new Set();
const $=id=>document.getElementById(id);
function refresh(){$('screen').src='/composite.png?v='+version+'&hide='+[...hidden].join(',')}
function sync(container,items,make){const have=[...container.querySelectorAll('[data-key]')].map(e=>e.dataset.key);
  for(const item of items)if(!have.includes(item))container.appendChild(make(item))}
async function poll(){
  try{const s=await (await fetch('/state')).json();
    const layers=s.layers.slice().sort((a,b)=>a.zone-b.zone||a.priority-b.priority||a.order-b.order||a.shown-b.shown);
    $('phase').textContent=s.phase+' | '+layers.filter(l=>l.visible).length+' windows shown';
    $('log').textContent=s.log.join('\\n');
    sync($('target'),s.apps,a=>{const o=document.createElement('option');o.value=a;o.textContent=a;o.dataset.key=a;return o});
    sync($('keys'),s.keys,a=>{const b=document.createElement('button');b.textContent=a;b.dataset.key=a;
      b.onclick=()=>fetch('/key',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({key:a})});return b});
    sync($('logs'),s.logs,a=>{const b=document.createElement('button');b.textContent=a;b.dataset.key=a;
      b.onclick=()=>fetch('/log',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({app:a})});return b});
    $('layers').innerHTML='';
    for(const l of layers){const label=document.createElement('label');const box=document.createElement('input');
      box.type='checkbox';box.checked=!hidden.has(l.key);box.disabled=!l.visible;
      box.onchange=()=>{box.checked?hidden.delete(l.key):hidden.add(l.key);refresh()};
      label.appendChild(box);label.append(' '+l.key+' zone '+l.zone+'/'+l.priority+' '+l.w+'x'+l.h+'@'+l.x+','+l.y+(l.visible?'':' (hidden)'));
      $('layers').appendChild(label)}
    if(s.version!==version){version=s.version;refresh()}
  }catch(e){$('phase').textContent='disconnected'}
  setTimeout(poll,400)}
function pos(e){const r=$('screen').getBoundingClientRect();
  return [Math.round(e.clientX-r.left),Math.round(e.clientY-r.top)]}
async function touch(kind,e){const [x,y]=pos(e);
  const r=await fetch('/touch',{method:'POST',headers:{'Content-Type':'application/json'},
    body:JSON.stringify({kind,x,y,target:$('target').value,hidden:[...hidden]})});
  const j=await r.json();$('last').textContent=kind+' '+x+','+y+' -> '+(j.layer||'no window')+(j.sent?'':' (not sent)')}
$('screen').onmousedown=e=>{e.preventDefault();down=true;touch('d',e)};
$('screen').onmousemove=e=>{if(down&&Date.now()-lastMove>120){lastMove=Date.now();touch('m',e)}};
window.onmouseup=e=>{if(down){down=false;touch('u',e)}};
poll();
</script></body></html>"""


def page():
    return PAGE.encode()


def serve(session, port):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, body, kind, status=200):
            self.send_response(status)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(body)

        def body(self):
            return json.loads(self.rfile.read(min(int(self.headers.get('Content-Length', 0)), 4096)))

        def do_GET(self):
            path, _, query = self.path.partition('?')
            if path == '/':
                return self.reply(page(), 'text/html; charset=utf-8')
            if path == '/state':
                return self.reply(json.dumps(session.state()).encode(), 'application/json')
            if path == '/composite.png':
                hide = re.search(r'(?:^|&)hide=([a-z0-9.,]*)', query)
                hidden = tuple(key for key in (hide[1].split(',') if hide else []) if key)
                return self.reply(session.composite_png(hidden), 'image/png')
            match = re.fullmatch(r'/frame/([a-z]{1,24}\.\d{1,6})\.png', path)
            if match:
                data = session.layer_png(match[1])
                if data:
                    return self.reply(data, 'image/png')
            self.reply(b'not found', 'text/plain', 404)

        def do_POST(self):
            try:
                body = self.body()
                if self.path in ('/log', '/file'):
                    # /log: tail of one native log, shown in the log panel.
                    # /file: the whole log, saved as logs/<name>-guest-<app>.log.
                    app = body['app']
                    if not isinstance(app, str) or not NAME.fullmatch(app):
                        raise ValueError(app)
                    command = 'l' if self.path == '/log' else 'f'
                    return self.reply(json.dumps({'sent': session.send(f'{command} {app}')}).encode(), 'application/json')
                if self.path == '/key':
                    # A hardware key by name (KEYS), injected by guest/live.sh.
                    descriptor = KEYS[body['key']]
                    return self.reply(json.dumps({'sent': session.send(f'k {descriptor}')}).encode(), 'application/json')
                if self.path != '/touch':
                    return self.reply(b'not found', 'text/plain', 404)
                kind, target = body['kind'], body.get('target', 'auto')
                if kind not in ('d', 'm', 'u') or not isinstance(target, str) or \
                        (target != 'auto' and not NAME.fullmatch(target)):
                    raise ValueError(kind)
                hidden = tuple(key for key in body.get('hidden', []) if isinstance(key, str))
                layer, sent = session.touch(kind, body['x'], body['y'], target, hidden)
            except (ValueError, KeyError, TypeError):
                return self.reply(b'{"error":"bad request"}', 'application/json', 400)
            self.reply(json.dumps({'layer': layer, 'sent': sent}).encode(), 'application/json')

    server = ThreadingHTTPServer(('127.0.0.1', port), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def build_image(overlay, renderer='softpipe', profile=False, fbcomp=False):
    image = BASE/'images/live.cpio.gz'
    base = BASE/'images/render.cpio.gz'
    if not base.is_file():
        raise SystemExit('images/render.cpio.gz is missing; run tools/pack_initrd.py guest images/render.cpio.gz')
    with tempfile.TemporaryDirectory() as temporary:
        payload = Path(temporary)/'overlay'
        shutil.copytree(overlay, payload)
        (payload/'live').write_text('enable\n')
        (payload/'unitd').write_text('enable\n')
        (payload/'gallium-driver').write_text(renderer+'\n')
        if profile:
            (payload/'gl-profile').write_text('enable\n')
        if fbcomp:
            (payload/'fbcomp').write_text('enable\n')
        image.write_bytes(pack(gzip.decompress(base.read_bytes()), payload))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--overlay', type=Path, default=BASE/'guest/overlays/main-screen')
    parser.add_argument('--port', type=int, default=8765)
    parser.add_argument('--smp', type=int, choices=range(1, 5), default=4,
                        help='Emulated i.MX6 cores (1-4, the board maximum); each runs on its own host thread')
    parser.add_argument('--name', default='live')
    parser.add_argument('--renderer', choices=['softpipe', 'llvmpipe'], default='softpipe',
                        help='Mesa software rasterizer for the apps (llvmpipe JIT-compiles shaders)')
    parser.add_argument('--profile', action='store_true',
                        help='Apps log NAC_PROF lines: CPU time in GL draw/upload/shader/publish/swap vs total')
    parser.add_argument('--qemu-display', action='store_true',
                        help="Show the screen in QEMU's own window: needs"
                             ' the LCDIF-patched QEMU in tools/qemu-fb '
                             '(patches/qemu-11.1.0-imx6-lcdif.patch) and images/board-lcdif.dtb (tools/dtb.py --lcdif)')
    parser.add_argument('--no-window', action='store_true', help='Do not open the desktop window (browser page only)')
    parser.add_argument('--boot-seconds', type=int, default=180)
    parser.add_argument('--command-timeout', type=int, default=300)
    parser.add_argument('--minutes', type=float, default=0, help='End the session after this many minutes (0: until Ctrl+C)')
    args = parser.parse_args()
    if not args.overlay.is_dir():
        parser.error(f'Overlay directory not found: {args.overlay}')
    if not args.name.replace('-', '').replace('_', '').isalnum():
        parser.error('name may contain letters, digits, hyphens and underscores')
    card = BASE/'images/rootfs-sd.img'
    if not card.exists():
        parser.error('Run prepare.py --rootfs to create images/rootfs-sd.img')
    logs = BASE/'logs'
    logs.mkdir(exist_ok=True)
    from qemu_path import qemu_exe
    qemu, dtb, display = qemu_exe(), BASE/'images/board-headless.dtb', ['-display', 'none']
    if args.qemu_display:
        # The USB tablet makes QEMU's window an absolute pointer, so clicks are not
        # grabbed; qemu_touch turns them into guest touches.
        qemu, dtb = BASE/'tools/qemu-fb/qemu-system-arm.exe', BASE/'images/board-lcdif.dtb'
        display = ['-display', 'sdl', '-device', 'usb-tablet', '-name', f'NAC {args.name}']
        for needed in (qemu, dtb):
            if not needed.is_file():
                parser.error(f'--qemu-display needs {needed}')
        args.no_window = True  # QEMU's window replaces the desktop window
    initrd = build_image(args.overlay, args.renderer, args.profile, args.qemu_display)
    log = logs/f'{args.name}-serial.log'
    log.write_text('')
    session = Session(log)
    server = serve(session, args.port)
    print(f'Live view: http://127.0.0.1:{args.port}/  (serial log: {log})', flush=True)
    window = None
    if not args.no_window and sys.platform == 'win32':
        from screen_window import ScreenWindow
        window = ScreenWindow(session, f'NAC {args.name}')

    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        console_port = probe.getsockname()[1]
    command = [str(qemu),
        '-M', 'sabrelite', '-accel', 'tcg,thread=multi', '-smp', str(args.smp), '-m', '1G',
        '-device', 'loader,addr=0x02098000,data=0x349,data-len=4',
        *display, '-monitor', 'none',
        '-chardev', f'socket,id=console,host=127.0.0.1,port={console_port},server=on,wait=on',
        '-serial', 'chardev:console', '-nic', 'none',
        '-kernel', str(BASE/'images/zImage'), '-dtb', str(dtb.resolve()),
        '-initrd', str(initrd.resolve()),
        '-append', 'console=ttymxc0,115200 earlyprintk debug ignore_loglevel clk_ignore_unused nowatchdog rdinit=/bin/sh',
        '-drive', f'file={card},if=none,id=nacroot,format=raw,snapshot=on',
        '-device', 'sd-card,drive=nacroot,bus=sd-bus']
    with (logs/f'{args.name}-qemu.log').open('wb') as out:
        process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
        touch = None
        if args.qemu_display and sys.platform == 'win32':
            from qemu_touch import QemuTouch
            touch = QemuTouch(session, process.pid)
        try:
            for _ in range(80):
                try:
                    terminal = socket.create_connection(('127.0.0.1', console_port), timeout=2)
                    break
                except OSError:
                    if process.poll() is not None:
                        raise SystemExit('QEMU exited; inspect the QEMU log')
                    time.sleep(.25)
            else:
                raise SystemExit('QEMU console did not become ready')
            terminal.settimeout(None)
            session.terminal = terminal
            console = {'text': ''}

            def reader():
                while True:
                    try:
                        data = terminal.recv(65536)
                    except OSError:
                        break
                    if not data:
                        break
                    text = data.decode(errors='replace')
                    with session.lock:
                        console['text'] = (console['text']+text)[-20000:]
                    session.feed(text)
            threading.Thread(target=reader, daemon=True).start()

            def wait_prompt(seconds, since):
                deadline = time.monotonic()+seconds
                while time.monotonic() < deadline:
                    with session.lock:
                        tail = console['text'][since:] if since <= len(console['text']) else console['text']
                    if PROMPT.search(tail.replace('\r', '')):
                        return True
                    if process.poll() is not None:
                        raise SystemExit('QEMU exited; inspect the QEMU log')
                    time.sleep(.2)
                return False

            def execute(line, seconds):
                with session.lock:
                    console['text'] = ''
                session.send(line)
                return wait_prompt(seconds, 0)

            session.phase = 'booting kernel'
            if not wait_prompt(args.boot_seconds, 0):
                raise SystemExit('Guest shell did not become ready; inspect the serial log')
            session.phase = 'starting native HMI (this takes several minutes)'
            lines = ['echo NAC_TCG_SHELL_OK', 'NAC_GUEST_ENTRY=hmi-display-start.sh', 'NAC_ROOTFS_MODE=rw',
                     'export NAC_HMI_DISPLAY_ON=1']
            lines += [line for line in (BASE/'tools/enter-guest.sh').read_text().replace('\r', '').splitlines() if line.strip()]
            for line in lines:
                if not execute(line, args.command_timeout):
                    print(f'Warning: no prompt after: {line}', flush=True)
            session.phase = 'live (apps still starting; Radio appears after display-on)'
            session.send('/mnt/root/bin/busybox chroot /mnt/root /bin/sh /tmp/nac/live.sh')
            print('Guest started; streaming frames. Press Ctrl+C to end the session.', flush=True)
            deadline = time.monotonic()+args.minutes*60 if args.minutes else None
            while process.poll() is None and (deadline is None or time.monotonic() < deadline):
                if window and window.closed.is_set():
                    print('Window closed; ending session.', flush=True)
                    break
                time.sleep(.5)
        except KeyboardInterrupt:
            print('Ending session.', flush=True)
        finally:
            server.shutdown()
            if window:
                window.close()
            if touch:
                touch.close()
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
            if session.layers:
                (logs/f'{args.name}-composite-last.png').write_bytes(session.composite_png())
            for key in list(session.layers):
                data = session.layer_png(key)
                if data:
                    (logs/f"{args.name}-{key.replace('.', '-')}-last.png").write_bytes(data)
    print(f'Serial log: {log}')


if __name__ == '__main__':
    main()
