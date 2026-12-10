"""Validate diagnostic frame transfers and write RGB PNGs without extra packages."""
import base64
import io
import gzip
import re
import struct
import zlib


def read_frame(console, marker, width, height, compressed=False):
    pattern = re.escape(marker+'_BEGIN')+r'\r?\n([A-Za-z0-9+/=\s]+)\r?\n'+re.escape(marker+'_END')
    match = re.search(pattern, console)
    if not match:
        raise ValueError('Missing or malformed frame transfer: '+marker)
    data = base64.b64decode(''.join(match[1].split()), validate=True)
    header = f'P6\n{width} {height}\n255\n'.encode()
    expected = len(header)+width*height*3
    if compressed:
        # A corrupt guest transfer cannot expand past this diagnostic's frame size.
        try:
            with gzip.GzipFile(fileobj=io.BytesIO(data)) as stream:
                data = stream.read(expected+1)
        except (OSError, EOFError, zlib.error) as error:
            raise ValueError('Invalid compressed frame') from error
    if len(data) != expected or not data.startswith(header):
        raise ValueError('Unexpected PPM header or pixel count')
    return data


def read_qt_quick_frame(console):
    width, height = 800, 480
    ppm = read_frame(console, 'NAC_QT_QUICK_FRAME', width, height, compressed=True)
    pixels = ppm[-width*height*3:]
    for (x, y), expected in [((20, 20), b'\x10\x20\x40'), ((220, 300), b'\xd0\x30\x30'),
                             ((580, 300), b'\x30\xd0\x60')]:
        offset = (y*width+x)*3
        if pixels[offset:offset+3] != expected:
            raise ValueError(f'Qt Quick frame has the wrong color at ({x}, {y})')
    # Text is the only white element in this band of the diagnostic scene.
    for y in range(72, 140):
        row = (y*width+100)*3
        if any(pixels[offset:offset+3] == b'\xff\xff\xff' for offset in range(row, row+440*3, 3)):
            return ppm
    raise ValueError('Qt Quick frame is missing the white text')


def png_bytes(ppm, width, height):
    header = f'P6\n{width} {height}\n255\n'.encode()
    if not ppm.startswith(header) or len(ppm) != len(header)+width*height*3:
        raise ValueError('Unexpected PPM header or pixel count')
    def chunk(kind, data):
        return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))
    rgb = ppm[len(header):]
    stride = width*3
    rows = b''.join(b'\0'+rgb[y*stride:(y+1)*stride] for y in range(height))
    return (b'\x89PNG\r\n\x1a\n'+
            chunk(b'IHDR',struct.pack('>IIBBBBB',width,height,8,2,0,0,0))+
            chunk(b'IDAT',zlib.compress(rows))+chunk(b'IEND',b''))
