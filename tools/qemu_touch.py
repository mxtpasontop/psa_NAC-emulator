"""Turn mouse clicks in QEMU's own display window into guest touches (Windows).

The emulated board has no touchscreen. live.py --qemu-display gives QEMU a USB
tablet so its window treats the mouse as an absolute pointer and never grabs
it; this module watches the mouse with a low-level hook and, while the left
button is held over the QEMU window's client area, sends the same
down/move/up touches as the desktop window (session.touch). Events are passed
on unchanged, so QEMU and other windows keep working.

Windows drops a low-level hook whose callback answers late, and live.py's
threads compete for Python's GIL, so the hook runs in its own process
(`python qemu_touch.py <qemu pid>` prints `d|m|u x y` lines) and
QemuTouch relays its output.
"""
import ctypes
import queue
import subprocess
import sys
import threading
import time
from ctypes import wintypes

WH_MOUSE_LL, WM_QUIT = 14, 0x0012
WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP = 0x0200, 0x0201, 0x0202
GA_ROOT = 2
WIDTH, HEIGHT = 800, 480
MOVE_INTERVAL = .12  # seconds between drag updates (the guest console is slow)


class MSLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [('pt', wintypes.POINT), ('mouseData', wintypes.DWORD), ('flags', wintypes.DWORD),
                ('time', wintypes.DWORD), ('dwExtraInfo', ctypes.c_size_t)]


HOOKPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, ctypes.c_int, wintypes.WPARAM, wintypes.LPARAM)
ENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def _api():
    user32, kernel32 = ctypes.WinDLL('user32', use_last_error=True), ctypes.WinDLL('kernel32')
    user32.SetWindowsHookExW.argtypes = [ctypes.c_int, HOOKPROC, wintypes.HINSTANCE, wintypes.DWORD]
    user32.SetWindowsHookExW.restype = wintypes.HHOOK
    user32.CallNextHookEx.argtypes = [wintypes.HHOOK, ctypes.c_int, wintypes.WPARAM, wintypes.LPARAM]
    user32.CallNextHookEx.restype = ctypes.c_ssize_t
    user32.UnhookWindowsHookEx.argtypes = [wintypes.HHOOK]
    user32.EnumWindows.argtypes = [ENUMPROC, wintypes.LPARAM]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.WindowFromPoint.argtypes = [wintypes.POINT]
    user32.WindowFromPoint.restype = wintypes.HWND
    user32.GetAncestor.argtypes = [wintypes.HWND, wintypes.UINT]
    user32.GetAncestor.restype = wintypes.HWND
    user32.ScreenToClient.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
    user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user32.GetMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
    user32.PostThreadMessageW.argtypes = [wintypes.DWORD, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
    kernel32.GetModuleHandleW.restype = wintypes.HMODULE
    return user32, kernel32


class QemuTouch:
    """Relays the hook process's touches to session.touch."""
    def __init__(self, session, pid):
        self.session = session
        self.process = subprocess.Popen([sys.executable, __file__, str(pid)], stdout=subprocess.PIPE,
                                        stdin=subprocess.DEVNULL, text=True)
        threading.Thread(target=self._relay, daemon=True).start()

    def _relay(self):
        for line in self.process.stdout:
            parts = line.split()
            if len(parts) == 3 and parts[0] in ('d', 'm', 'u'):
                try:
                    self.session.touch(parts[0], int(parts[1]), int(parts[2]))
                except Exception:  # a dropped touch must not stop input
                    pass

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()


class Hook:
    def __init__(self, pid, emit):
        self.pid, self.emit = pid, emit
        self.user32, self.kernel32 = _api()
        self.hwnd = None
        self.pressed = False
        self.last_move = 0.
        self.touches = queue.Queue()
        self.thread_id = None
        self.raw = queue.Queue()
        threading.Thread(target=self._emit_touches, daemon=True).start()
        threading.Thread(target=self._map, daemon=True).start()

    def close(self):
        if self.thread_id:
            self.user32.PostThreadMessageW(self.thread_id, WM_QUIT, 0, 0)

    def _emit_touches(self):
        while True:
            self.emit(*self.touches.get())

    def _map(self):
        # Hook coordinates are physical pixels. Windows resets a thread's DPI
        # awareness while it runs a hook callback, so map them here, on a thread
        # made per-monitor aware (window sizes in physical pixels too).
        try:
            self.user32.SetThreadDpiAwarenessContext.restype = ctypes.c_void_p
            self.user32.SetThreadDpiAwarenessContext.argtypes = [ctypes.c_void_p]
            self.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))  # per-monitor v2
        except AttributeError:  # before Windows 10 1607
            pass
        while True:
            message, x, y = self.raw.get()
            if message == WM_MOUSEMOVE and not self.pressed:
                continue
            try:
                self._mouse(message, wintypes.POINT(x, y))
            except Exception:
                pass

    def _window(self):
        """QEMU's visible top-level window (found again if it was recreated)."""
        if self.hwnd and self.user32.IsWindowVisible(self.hwnd):
            return self.hwnd
        found = []

        def visit(hwnd, _):
            owner = wintypes.DWORD()
            self.user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
            if owner.value == self.pid and self.user32.IsWindowVisible(hwnd):
                found.append(hwnd)
                return False
            return True
        self.user32.EnumWindows(ENUMPROC(visit), 0)
        self.hwnd = found[0] if found else None
        return self.hwnd

    def _guest_point(self, point):
        """Guest coordinates for a screen point over QEMU's client area, else None."""
        hwnd = self._window()
        if not hwnd or self.user32.GetAncestor(self.user32.WindowFromPoint(point), GA_ROOT) != hwnd:
            return None
        client = wintypes.POINT(point.x, point.y)
        self.user32.ScreenToClient(hwnd, ctypes.byref(client))
        rect = wintypes.RECT()
        self.user32.GetClientRect(hwnd, ctypes.byref(rect))
        if rect.right <= 0 or rect.bottom <= 0:
            return None
        if not (0 <= client.x < rect.right and 0 <= client.y < rect.bottom):
            return None
        return client.x*WIDTH//rect.right, client.y*HEIGHT//rect.bottom

    def _clamped(self, point):
        hwnd = self._window()
        if not hwnd:
            return None
        client = wintypes.POINT(point.x, point.y)
        self.user32.ScreenToClient(hwnd, ctypes.byref(client))
        rect = wintypes.RECT()
        self.user32.GetClientRect(hwnd, ctypes.byref(rect))
        if rect.right <= 0 or rect.bottom <= 0:
            return None
        x = min(max(client.x, 0), rect.right-1)*WIDTH//rect.right
        y = min(max(client.y, 0), rect.bottom-1)*HEIGHT//rect.bottom
        return x, y

    def _mouse(self, message, point):
        if message == WM_LBUTTONDOWN:
            spot = self._guest_point(point)
            if spot:
                self.pressed = True
                self.touches.put(('d', *spot))
        elif message == WM_MOUSEMOVE and self.pressed:
            now = time.monotonic()
            if now-self.last_move >= MOVE_INTERVAL:
                self.last_move = now
                spot = self._clamped(point)
                if spot:
                    self.touches.put(('m', *spot))
        elif message == WM_LBUTTONUP and self.pressed:
            self.pressed = False
            spot = self._clamped(point)
            if spot:
                self.touches.put(('u', *spot))

    def run(self):
        self.thread_id = self.kernel32.GetCurrentThreadId()
        def hook(code, wparam, lparam):
            if code >= 0:
                try:
                    info = ctypes.cast(lparam, ctypes.POINTER(MSLLHOOKSTRUCT)).contents
                    if wparam in (WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP):
                        self.raw.put((wparam, info.pt.x, info.pt.y))  # mapped on _map's thread
                except Exception:
                    pass
            return self.user32.CallNextHookEx(None, code, wparam, lparam)
        self._proc = HOOKPROC(hook)  # keep a reference while the hook is installed
        handle = self.user32.SetWindowsHookExW(WH_MOUSE_LL, self._proc, self.kernel32.GetModuleHandleW(None), 0)
        if not handle:
            print(f'QEMU window touch unavailable (hook error {ctypes.get_last_error()})', flush=True)
            return
        message = wintypes.MSG()
        try:
            while self.user32.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
                pass
        finally:
            self.user32.UnhookWindowsHookEx(handle)


def _exit_with(pid):
    """Ends this helper when QEMU exits (live.py normally terminates it first)."""
    import os
    kernel32 = ctypes.WinDLL('kernel32')
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    handle = kernel32.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE
    if handle:
        kernel32.WaitForSingleObject(handle, 0xFFFFFFFF)
    os._exit(0)


if __name__ == '__main__':
    import os

    def emit(kind, x, y):
        try:
            print(kind, x, y, flush=True)
        except OSError:  # live.py is gone
            os._exit(0)
    qemu_pid = int(sys.argv[1])
    threading.Thread(target=_exit_with, args=(qemu_pid,), daemon=True).start()
    Hook(qemu_pid, emit).run()
