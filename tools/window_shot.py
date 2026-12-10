"""Save a PNG of a desktop window's client area (e.g. QEMU's display window).

Usage: python tools/window_shot.py <title substring> <output.png>
Uses PrintWindow, so the window may be covered by others (not minimized).
"""
import ctypes
import struct
import sys
import zlib
from ctypes import wintypes

user32, gdi32 = ctypes.WinDLL('user32'), ctypes.WinDLL('gdi32')
user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
gdi32.GetDIBits.argtypes = [wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT,
                            ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
gdi32.CreateCompatibleBitmap.restype = wintypes.HBITMAP
gdi32.CreateCompatibleDC.restype = wintypes.HDC
user32.GetDC.restype = wintypes.HDC
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wintypes.HDC]
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
gdi32.CreateCompatibleBitmap.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]


def find(title):
    found = []
    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        buffer = ctypes.create_unicode_buffer(256)
        user32.GetWindowTextW(hwnd, buffer, 256)
        if title in buffer.value and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True
    user32.EnumWindows(visit, 0)
    return found[0] if found else None


def png(width, height, bgra):
    rows = b''.join(b'\0'+bytes(bgra[y*width*4+x*4+c] for x in range(width) for c in (2, 1, 0))
                    for y in range(height))
    def chunk(kind, data):
        return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))+
            chunk(b'IDAT', zlib.compress(rows, 6))+chunk(b'IEND', b''))


def main():
    hwnd = find(sys.argv[1])
    if not hwnd:
        raise SystemExit(f'No visible window with "{sys.argv[1]}" in its title')
    rect = wintypes.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rect))
    width, height = rect.right, rect.bottom
    screen = user32.GetDC(None)
    memory = gdi32.CreateCompatibleDC(screen)
    bitmap = gdi32.CreateCompatibleBitmap(screen, width, height)
    gdi32.SelectObject(memory, bitmap)
    user32.PrintWindow(hwnd, memory, 1)  # PW_CLIENTONLY
    header = struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
    info = ctypes.create_string_buffer(header, 44)
    pixels = ctypes.create_string_buffer(width*height*4)
    gdi32.GetDIBits(memory, bitmap, 0, height, pixels, info, 0)
    gdi32.DeleteObject(bitmap); gdi32.DeleteDC(memory); user32.ReleaseDC(None, screen)
    open(sys.argv[2], 'wb').write(png(width, height, pixels.raw))
    print(f'{sys.argv[2]}: {width}x{height}')


if __name__ == '__main__':
    main()
