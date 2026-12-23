"""Interactive Windows regression for native_surface_lab. Keep the pointer still.

Move only the test window under the cursor. No synthetic mouse messages or
cursor warps. Sample the visible metal through the Canvas DC.
"""
import ctypes as ct
from ctypes import wintypes as win
from pathlib import Path
import subprocess
import sys
import time
import tempfile

user = ct.windll.user32
gdi = ct.windll.gdi32
user.SetProcessDPIAware()
for fn in (user.GetDlgItem, user.FindWindowExW, user.GetDC, user.WindowFromPoint,
           gdi.CreateCompatibleDC, gdi.CreateCompatibleBitmap, gdi.SelectObject):
    fn.restype = win.HANDLE



def wait_for_form(proc):
    for _ in range(100):
        child = None
        while True:
            child = user.FindWindowExW(None, win.HWND(child), "Mocida.Native.Controls.v1", None)
            if not child:
                break
            pid = win.DWORD()
            user.GetWindowThreadProcessId(win.HWND(child), ct.byref(pid))
            if pid.value == proc.pid and user.IsWindowVisible(win.HWND(child)):
                return win.HWND(child)
        if proc.poll() is not None:
            break
        time.sleep(.05)
    raise RuntimeError("Surface Lab did not open")


def bounds(window):
    rect = win.RECT()
    if not user.GetWindowRect(window, ct.byref(rect)):
        raise ct.WinError()
    return rect


def capture(canvas, target):
    area, panel = bounds(canvas), bounds(target)
    dc = win.HDC(user.GetDC(canvas))
    temp = win.HDC(gdi.CreateCompatibleDC(dc))
    image = win.HANDLE(gdi.CreateCompatibleBitmap(dc, area.right - area.left, area.bottom - area.top))
    previous = win.HANDLE(gdi.SelectObject(temp, image))
    try:
        if not gdi.BitBlt(temp, panel.left-area.left, panel.top-area.top,
                          panel.right-panel.left, panel.bottom-panel.top, dc,
                          panel.left-area.left, panel.top-area.top, 0xCC0020):
            raise RuntimeError("Canvas readback failed")
        return [gdi.GetPixel(temp, x - area.left, y - area.top)
                for y in range(panel.top + 12, panel.bottom - 12, 5)
                for x in range(panel.left + 12, panel.right - 12, 5)]
    finally:
        gdi.SelectObject(temp, previous)
        gdi.DeleteObject(image)
        gdi.DeleteDC(temp)
        user.ReleaseDC(canvas, dc)


def run(executable):
    source = Path(__file__).resolve().parents[2] / "mui/examples/native_surface_lab.mui"
    # Freeze the ambient current and wave trail so a moving highlight
    # can only come from the actual pointer, never from an idle frame.
    with tempfile.TemporaryDirectory() as directory:
        frozen = Path(directory) / "hover.mui"
        frozen.write_text(source.read_text(encoding="utf-8").replace(
            'effect: "liquid-metal"', 'effect: "liquid-metal", reduceMotion: true'
        ), encoding="utf-8")
        check_hover(executable, frozen)


def check_hover(executable, source):
    # Request a visible launch even when the caller is a background shell.
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 1
    proc = subprocess.Popen([executable, source], startupinfo=startup)
    window = None
    try:
        window = wait_for_form(proc)
        canvas = win.HWND(user.GetDlgItem(window, 100))
        target = win.HWND(user.GetDlgItem(window, 101))
        for _ in range(60):
            cloaked = win.DWORD()
            ct.windll.dwmapi.DwmGetWindowAttribute(window, 14, ct.byref(cloaked), 4)
            if not cloaked.value:
                break
            time.sleep(.05)
        time.sleep(.5)
        last = None
        for fraction in (.12, .32, .54, .76, .88):
            pointer = win.POINT()
            user.GetCursorPos(ct.byref(pointer))
            frame, panel = bounds(window), bounds(target)
            x = pointer.x - round((panel.right - panel.left) * fraction) + frame.left - panel.left
            y = pointer.y - (panel.bottom - panel.top) // 2 + frame.top - panel.top
            if not user.SetWindowPos(window, win.HWND(-1), x, y, 0, 0, 1):
                raise ct.WinError()
            time.sleep(.22)
            cloaked = win.DWORD()
            ct.windll.dwmapi.DwmGetWindowAttribute(window, 14, ct.byref(cloaked), 4)
            if cloaked.value:
                raise RuntimeError("Launch from a visible desktop session, test window is cloaked")
            cursor = win.POINT()
            user.GetCursorPos(ct.byref(cursor))
            if abs(cursor.x-pointer.x) > 10 or abs(cursor.y-pointer.y) > 10:
                raise RuntimeError("Keep the cursor stationary near the center of the screen")
            if user.WindowFromPoint(pointer) != target.value:
                raise RuntimeError("Expected pointer over metal. Check the display bounds.")
            current = capture(canvas, target)
            if last is not None:
                changed = sum(a != b for a, b in zip(last, current))
                if changed < len(current) // 4:
                    raise RuntimeError(f"Metal did not track the cursor ({changed} changes)")
                print(f"{changed}/{len(current)} samples changed")
            last = current
    finally:
        if window:
            user.PostMessageW(window, 0x10, 0, 0)
        else:
            proc.terminate()
        proc.wait(timeout=6)


if __name__ == "__main__":
    run(sys.argv[1])
