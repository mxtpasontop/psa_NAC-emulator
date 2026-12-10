import base64
import gzip
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
import live  # noqa: E402


def block(app, number, x=0, y=0, width=live.WIDTH, height=live.HEIGHT, pixel=b'\0\0\0\xff',
          visible=1, zone=0, priority=10, order=1):
    header = f'NACW1 {x} {y} {width} {height} {visible} {zone} {priority} {order}\n'.encode()
    data = header+(pixel*(width*height) if visible else b'')
    payload = base64.encodebytes(gzip.compress(data)).decode()
    return f'NAC_LIVE_BEGIN {app}.{number}\n{payload}NAC_LIVE_END\n'


class FakeTerminal:
    def __init__(self):
        self.data = b''

    def sendall(self, data):
        self.data += data


class LiveSessionTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.session = live.Session(Path(self.directory.name)/'serial.log')

    def tearDown(self):
        self.directory.cleanup()

    def test_windows_split_across_chunks_are_reassembled(self):
        text = 'boot line\n'+block('radio', 3, pixel=bytes([1, 2, 3, 255]))+'after\n'
        for start in range(0, len(text), 777):
            self.session.feed(text[start:start+777])
        layer = self.session.layers['radio.3']
        self.assertEqual((layer['app'], layer['id'], layer['frames']), ('radio', 3, 1))
        self.assertEqual(layer['rgba'], bytes([1, 2, 3, 255])*(live.WIDTH*live.HEIGHT))
        self.assertIn('boot line', self.session.recent)
        self.assertIn('after', self.session.recent)

    def test_corrupt_or_inconsistent_windows_are_dropped(self):
        self.session.feed('NAC_LIVE_BEGIN radio.1\n!!!!\nNAC_LIVE_END\n')
        bad = gzip.compress(b'NACW1 0 0 10 10 1 0 0 0\n'+b'\0'*16)
        self.session.feed(f'NAC_LIVE_BEGIN radio.2\n{base64.b64encode(bad).decode()}\nNAC_LIVE_END\n')
        too_wide = gzip.compress(b'NACW1 0 0 801 1 1 0 0 0\n'+b'\0'*801*4)
        self.session.feed(f'NAC_LIVE_BEGIN radio.3\n{base64.b64encode(too_wide).decode()}\nNAC_LIVE_END\n')
        self.assertEqual(self.session.layers, {})

    def test_stacking_follows_zone_then_priority_then_show_order(self):
        self.session.feed(block('hmi', 1, zone=6, priority=20, order=5) +      # welcome screen
                          block('hmi', 2, zone=-2, priority=10, order=9) +     # background panel
                          block('radio', 1, zone=0, priority=10, order=50) +   # main screen
                          block('media', 1, zone=0, priority=10, order=70))    # main screen, shown later
        self.assertEqual([layer['key'] for layer in self.session.stack()],
                         ['hmi.2', 'radio.1', 'media.1', 'hmi.1'])
        # Hiding the welcome screen leaves the most recently shown main screen on top.
        self.session.feed(block('hmi', 1, visible=0, zone=6, priority=20, order=5))
        self.assertEqual(self.session.stack()[-1]['key'], 'media.1')
        self.assertFalse(self.session.layers['hmi.1']['visible'])

    def test_composite_places_cropped_windows(self):
        self.session.feed(block('radio', 1, pixel=bytes([0, 0, 255, 255])) +
                          block('hmi', 4, x=0, y=0, width=800, height=54, pixel=bytes([255, 0, 0, 255]), zone=1) +
                          block('sysapp', 2, x=100, y=200, width=10, height=10, pixel=bytes([0, 128, 0, 128]), zone=9))
        image = live.composite(self.session.stack())
        pixel = lambda x, y: image[(y*live.WIDTH+x)*4:(y*live.WIDTH+x)*4+4]
        self.assertEqual(pixel(5, 5), bytes([255, 0, 0, 255]))       # status line on top
        self.assertEqual(pixel(5, 60), bytes([0, 0, 255, 255]))      # main screen below it
        # Premultiplied half-transparent green over blue: 0+0, 128+0, 0+255*127/255.
        self.assertEqual(pixel(105, 205), bytes([0, 128, 127, 255]))
        self.assertTrue(self.session.composite_png().startswith(b'\x89PNG\r\n\x1a\n'))

    def test_touch_targets_topmost_opaque_window_in_local_coordinates(self):
        terminal = FakeTerminal()
        self.session.terminal = terminal
        self.session.send = lambda line: terminal.sendall((line+'\n').encode()) or True
        self.session.feed(block('radio', 1) +
                          block('hmi', 7, x=200, y=100, width=400, height=200, zone=5) +
                          block('hmi', 8, x=0, y=0, width=800, height=480, pixel=bytes(4), zone=8))
        self.assertEqual(self.session.touch('d', 250, 150), ('hmi.7', True))
        self.assertEqual(self.session.touch('m', 900, 150), ('hmi.7', True))
        self.assertEqual(self.session.touch('u', 0, 0), ('hmi.7', True))
        self.assertEqual(terminal.data.decode().splitlines(),
                         ['w hmi 7', 'd hmi 50 50', 'm hmi 399 50', 'u hmi'])
        # Outside the popup the transparent overlay is skipped.
        self.assertEqual(self.session.touch('d', 10, 10)[0], 'radio.1')
        # Hidden in the viewer: not a target.
        self.assertEqual(self.session.touch('d', 250, 150, hidden=('hmi.7',))[0], 'radio.1')

    def test_whole_log_blocks_are_saved_next_to_the_serial_log(self):
        payload = base64.encodebytes(gzip.compress(b'line one\nline two\n')).decode()
        text = f'before\nNAC_LIVE_FILE_BEGIN master\n{payload}NAC_LIVE_FILE_END\n'+block('radio', 1)
        for start in range(0, len(text), 50):
            self.session.feed(text[start:start+50])
        saved = Path(self.directory.name)/'serial-guest-master.log'
        self.assertEqual(saved.read_bytes(), b'line one\nline two\n')
        self.assertIn('radio.1', self.session.layers)
        self.assertTrue(any('NAC_LIVE_FILE_SAVED' in line for line in self.session.recent))

    def test_png_is_valid_rgba(self):
        png = live.rgba_png(bytes([10, 20, 30, 40])*6, 3, 2)
        self.assertTrue(png.startswith(b'\x89PNG\r\n\x1a\n'))
        start = png.index(b'IDAT')+4
        length = int.from_bytes(png[start-8:start-4], 'big')
        rows = zlib.decompress(png[start:start+length])
        self.assertEqual(rows[:5], b'\0'+bytes([10, 20, 30, 40]))
        self.assertEqual(len(rows), 2*(1+3*4))


if __name__ == '__main__':
    unittest.main()
