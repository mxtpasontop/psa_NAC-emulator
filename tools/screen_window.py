"""Native Windows desktop window for a live session (ctypes + Win32 GDI, no packages).

Shows the composited NAC screen at 800x480 (resizable; the picture scales) and
turns left-button presses, drags and releases into touches, the same way the
browser page does. Closing the window ends the session.

QEMU's own display window cannot show the HMI: the emulated sabrelite board
has no display controller that the firmware's kernel drives. The apps render in
software inside the guest and the frames arrive over the serial console.
"""
import ctypes
import queue
import threading
import time
from ctypes import wintypes

WIDTH, HEIGHT = 800, 480

WM_DESTROY, WM_PAINT, WM_CLOSE, WM_TIMER = 0x0002, 0x000F, 0x0010, 0x0113
WM_ERASEBKGND = 0x0014
WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP = 0x0200, 0x0201, 0x0202
WS_OVERLAPPEDWINDOW, WS_VISIBLE = 0x00CF0000, 0x10000000
CW_USEDEFAULT = -0x80000000
SW_SHOW, IDC_CROSS, COLOR_WINDOW = 5, 32515, 5
SRCCOPY, DIB_RGB_COLORS, HALFTONE = 0x00CC0020, 0, 4

LRESULT = ctypes.c_ssize_t
WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [('style', wintypes.UINT), ('lpfnWndProc', WNDPROC), ('cbClsExtra', ctypes.c_int),
                ('cbWndExtra', ctypes.c_int), ('hInstance', wintypes.HINSTANCE), ('hIcon', wintypes.HICON),
                ('hCursor', wintypes.HANDLE), ('hbrBackground', wintypes.HBRUSH),
                ('lpszMenuName', wintypes.LPCWSTR), ('lpszClassName', wintypes.LPCWSTR)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [('hdc', wintypes.HDC), ('fErase', wintypes.BOOL), ('rcPaint', wintypes.RECT),
                ('fRestore', wintypes.BOOL), ('fIncUpdate', wintypes.BOOL), ('rgbReserved', ctypes.c_byte*32)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [('biSize', wintypes.DWORD), ('biWidth', wintypes.LONG), ('biHeight', wintypes.LONG),
                ('biPlanes', wintypes.WORD), ('biBitCount', wintypes.WORD), ('biCompression', wintypes.DWORD),
                ('biSizeImage', wintypes.DWORD), ('biXPelsPerMeter', wintypes.LONG),
                ('biYPelsPerMeter', wintypes.LONG), ('biClrUsed', wintypes.DWORD), ('biClrImportant', wintypes.DWORD)]


def _api():
    user32, gdi32, kernel32 = ctypes.WinDLL('user32'), ctypes.WinDLL('gdi32'), ctypes.WinDLL('kernel32')
    sigs = {
        (user32, 'DefWindowProcW'): (LRESULT, [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]),
        (user32, 'RegisterClassW'): (wintypes.ATOM, [ctypes.POINTER(WNDCLASSW)]),
        (user32, 'CreateWindowExW'): (wintypes.HWND, [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                                      wintypes.DWORD, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                                      ctypes.c_int, wintypes.HWND, wintypes.HMENU,
                                                      wintypes.HINSTANCE, wintypes.LPVOID]),
        (user32, 'AdjustWindowRect'): (wintypes.BOOL, [ctypes.POINTER(wintypes.RECT), wintypes.DWORD, wintypes.BOOL]),
        (user32, 'GetMessageW'): (wintypes.BOOL, [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]),
        (user32, 'TranslateMessage'): (wintypes.BOOL, [ctypes.POINTER(wintypes.MSG)]),
        (user32, 'DispatchMessageW'): (LRESULT, [ctypes.POINTER(wintypes.MSG)]),
        (user32, 'PostQuitMessage'): (None, [ctypes.c_int]),
        (user32, 'PostMessageW'): (wintypes.BOOL, [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]),
        (user32, 'DestroyWindow'): (wintypes.BOOL, [wintypes.HWND]),
        (user32, 'BeginPaint'): (wintypes.HDC, [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]),
        (user32, 'EndPaint'): (wintypes.BOOL, [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]),
        (user32, 'InvalidateRect'): (wintypes.BOOL, [wintypes.HWND, wintypes.LPVOID, wintypes.BOOL]),
        (user32, 'GetClientRect'): (wintypes.BOOL, [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]),
        (user32, 'SetTimer'): (ctypes.c_size_t, [wintypes.HWND, ctypes.c_size_t, wintypes.UINT, wintypes.LPVOID]),
        (user32, 'SetWindowTextW'): (wintypes.BOOL, [wintypes.HWND, wintypes.LPCWSTR]),
        (user32, 'SetCapture'): (wintypes.HWND, [wintypes.HWND]),
        (user32, 'ReleaseCapture'): (wintypes.BOOL, []),
        (user32, 'LoadCursorW'): (wintypes.HANDLE, [wintypes.HINSTANCE, wintypes.LPVOID]),
        (user32, 'ShowWindow'): (wintypes.BOOL, [wintypes.HWND, ctypes.c_int]),
        (user32, 'SetProcessDPIAware'): (wintypes.BOOL, []),
        (gdi32, 'StretchDIBits'): (ctypes.c_int, [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                                  ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                                  ctypes.c_void_p, ctypes.POINTER(BITMAPINFOHEADER),
                                                  wintypes.UINT, wintypes.DWORD]),
        (gdi32, 'SetStretchBltMode'): (ctypes.c_int, [wintypes.HDC, ctypes.c_int]),
        (kernel32, 'GetModuleHandleW'): (wintypes.HMODULE, [wintypes.LPCWSTR]),
    }
    for (dll, name), (restype, argtypes) in sigs.items():
        function = getattr(dll, name)
        function.restype, function.argtypes = restype, argtypes
    return user32, gdi32, kernel32


def rgba_to_bgra(rgba):
    bgra = bytearray(rgba)
    bgra[0::4] = rgba[2::4]
    bgra[2::4] = rgba[0::4]
    return bytes(bgra)


class ScreenWindow:
    """Runs the window on its own thread. `closed` is set when the user closes it."""

    def __init__(self, session, title='NAC'):
        self.session = session
        self.title = title
        self.closed = threading.Event()
        self.hwnd = None
        self.frame = None          # BGRA bytes of the last composite
        self.version = -1
        self.down = False
        self.last_move = 0.0
        self.touches = queue.Queue()  # touches are sent at terminal pace off the UI thread
        threading.Thread(target=self._send_touches, daemon=True).start()
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def close(self):
        if self.hwnd:
            self.user32.PostMessageW(self.hwnd, WM_CLOSE, 0, 0)

    def _send_touches(self):
        while True:
            kind, x, y = self.touches.get()
            try:
                self.session.touch(kind, x, y)
            except Exception:  # a dropped touch must not end the window
                pass

    def _point(self, lparam):
        x, y = ctypes.c_short(lparam & 0xFFFF).value, ctypes.c_short((lparam >> 16) & 0xFFFF).value
        rect = wintypes.RECT()
        self.user32.GetClientRect(self.hwnd, ctypes.byref(rect))
        width, height = max(rect.right, 1), max(rect.bottom, 1)
        return min(max(x*WIDTH//width, 0), WIDTH-1), min(max(y*HEIGHT//height, 0), HEIGHT-1)

    def _refresh(self):
        version = self.session.version
        if version != self.version:
            self.version = version
            self.frame = rgba_to_bgra(self.session.composite_rgba())
            self.user32.InvalidateRect(self.hwnd, None, False)
        shown = len(self.session.stack())
        self.user32.SetWindowTextW(self.hwnd, f'{self.title} - {self.session.phase} | {shown} windows')

    def _paint(self):
        paint = PAINTSTRUCT()
        dc = self.user32.BeginPaint(self.hwnd, ctypes.byref(paint))
        rect = wintypes.RECT()
        self.user32.GetClientRect(self.hwnd, ctypes.byref(rect))
        frame = self.frame or b'\0\0\0\xff'*(WIDTH*HEIGHT)
        header = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), WIDTH, -HEIGHT, 1, 32, 0, 0, 0, 0, 0, 0)
        self.gdi32.SetStretchBltMode(dc, HALFTONE)
        self.gdi32.StretchDIBits(dc, 0, 0, rect.right, rect.bottom, 0, 0, WIDTH, HEIGHT,
                                 frame, ctypes.byref(header), DIB_RGB_COLORS, SRCCOPY)
        self.user32.EndPaint(self.hwnd, ctypes.byref(paint))

    def _procedure(self, hwnd, message, wparam, lparam):
        if message == WM_PAINT:
            self._paint()
            return 0
        if message == WM_ERASEBKGND:
            return 1
        if message == WM_TIMER:
            self._refresh()
            return 0
        if message == WM_LBUTTONDOWN:
            self.down = True
            self.user32.SetCapture(hwnd)
            self.touches.put(('d', *self._point(lparam)))
            return 0
        if message == WM_MOUSEMOVE and self.down:
            now = time.monotonic()
            if now-self.last_move >= .12:
                self.last_move = now
                self.touches.put(('m', *self._point(lparam)))
            return 0
        if message == WM_LBUTTONUP and self.down:
            self.down = False
            self.user32.ReleaseCapture()
            self.touches.put(('u', *self._point(lparam)))
            return 0
        if message == WM_CLOSE:
            self.user32.DestroyWindow(hwnd)
            return 0
        if message == WM_DESTROY:
            self.closed.set()
            self.user32.PostQuitMessage(0)
            return 0
        return self.user32.DefWindowProcW(hwnd, message, wparam, lparam)

    def _run(self):
        self.user32, self.gdi32, kernel32 = _api()
        try:
            self.user32.SetProcessDPIAware()
        except OSError:
            pass
        instance = kernel32.GetModuleHandleW(None)
        self._wndproc = WNDPROC(self._procedure)  # keep a reference for the window's lifetime
        window_class = WNDCLASSW(0, self._wndproc, 0, 0, instance, None,
                                 self.user32.LoadCursorW(None, ctypes.c_void_p(IDC_CROSS)),
                                 None, None, 'NacScreenWindow')
        self.user32.RegisterClassW(ctypes.byref(window_class))
        rect = wintypes.RECT(0, 0, WIDTH, HEIGHT)
        self.user32.AdjustWindowRect(ctypes.byref(rect), WS_OVERLAPPEDWINDOW, False)
        self.hwnd = self.user32.CreateWindowExW(0, 'NacScreenWindow', self.title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                                CW_USEDEFAULT, CW_USEDEFAULT, rect.right-rect.left,
                                                rect.bottom-rect.top, None, None, instance, None)
        if not self.hwnd:
            self.closed.set()
            return
        self.user32.ShowWindow(self.hwnd, SW_SHOW)
        self.user32.SetTimer(self.hwnd, 1, 100, None)
        message = wintypes.MSG()
        while self.user32.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
            self.user32.TranslateMessage(ctypes.byref(message))
            self.user32.DispatchMessageW(ctypes.byref(message))
        self.closed.set()
