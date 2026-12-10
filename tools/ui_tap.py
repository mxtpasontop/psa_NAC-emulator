"""Tap the live session's screen and record what happens (no desktop input).

Usage: python tools/ui_tap.py [--port 8765] [--settle 20] [--timeout 180]
                              [--shot NAME] [--copy-to DIR] [--drag X2,Y2]
                              [--key NAME] X Y

Sends a tap (or a drag to X2,Y2) through live.py's /touch API, then waits until
the layer list stops changing for --settle seconds (or --timeout), prints the
layers that appeared, disappeared or redrew, and saves the composite as
logs/screenshots/<NAME>.png when --shot is given. Coordinates are 800x480
screen pixels. Use X=-1 to only wait and capture.
"""
import argparse
import json
import time
import urllib.request
from pathlib import Path

BASE = Path(__file__).resolve().parents[1]


def call(port, path, body=None):
    data = None if body is None else json.dumps(body).encode()
    request = urllib.request.Request(f'http://127.0.0.1:{port}{path}', data=data,
                                     headers={'Content-Type': 'application/json'} if data else {})
    with urllib.request.urlopen(request, timeout=30) as response:
        payload = response.read()
    return payload if path.endswith('.png') else json.loads(payload)


def layers(port):
    return {layer['key']: (layer['visible'], layer['zone'], layer['frames'])
            for layer in call(port, '/state')['layers']}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('x', type=int)
    parser.add_argument('y', type=int)
    parser.add_argument('--port', type=int, default=8765)
    parser.add_argument('--settle', type=float, default=20)
    parser.add_argument('--timeout', type=float, default=180)
    parser.add_argument('--shot')
    parser.add_argument('--drag')
    parser.add_argument('--copy-to', help='also copy the screenshot into this folder')
    parser.add_argument('--key', help='press a hardware key by name (live.py KEYS) instead of tapping')
    args = parser.parse_args()
    before = layers(args.port)
    start = time.monotonic()
    if args.key:
        print(f"key {args.key} -> sent={call(args.port, '/key', {'key': args.key}).get('sent')}")
    elif args.x >= 0:
        answer = call(args.port, '/touch', {'kind': 'd', 'x': args.x, 'y': args.y})
        print(f"tap ({args.x},{args.y}) -> layer {answer.get('layer')} sent={answer.get('sent')}")
        if args.drag:
            x2, y2 = (int(value) for value in args.drag.split(','))
            for step in range(1, 6):
                time.sleep(.15)
                call(args.port, '/touch', {'kind': 'm', 'x': args.x+(x2-args.x)*step//5,
                                          'y': args.y+(y2-args.y)*step//5})
            end = (x2, y2)
        else:
            time.sleep(.3)
            end = (args.x, args.y)
        call(args.port, '/touch', {'kind': 'u', 'x': end[0], 'y': end[1]})
    last, changed = before, time.monotonic()
    while time.monotonic()-start < args.timeout:
        time.sleep(2)
        now = layers(args.port)
        if now != last:
            last, changed = now, time.monotonic()
        elif time.monotonic()-changed >= args.settle:
            break
    print(f'settled after {time.monotonic()-start:.0f} s')
    for key in sorted(set(before) | set(last)):
        old, new = before.get(key), last.get(key)
        if old == new:
            continue
        if old is None:
            print(f'  + {key} visible={new[0]} zone={new[1]} frames={new[2]}')
        elif new is None:
            print(f'  - {key}')
        else:
            notes = []
            if old[0] != new[0]:
                notes.append(f'visible {old[0]}->{new[0]}')
            if old[2] != new[2]:
                notes.append(f'frames {old[2]}->{new[2]}')
            print(f'  ~ {key} ' + ', '.join(notes))
    visible = [key for key, value in sorted(last.items(), key=lambda item: item[1][1]) if value[0]]
    print('visible now (by zone): ' + ' '.join(visible))
    if args.shot:
        path = BASE/'logs/screenshots'/f'{args.shot}.png'
        path.write_bytes(call(args.port, '/composite.png'))
        print(f'saved {path.relative_to(BASE)}')
        if args.copy_to:
            copy = Path(args.copy_to)/path.name
            copy.write_bytes(path.read_bytes())
            print(f'copied to {copy}')


if __name__ == '__main__':
    main()
