"""Compare actual SDL and Win32 control boxes; never inspect or move other windows.

Run with Windows Python 3.9+ from any directory. The target must be a local
Release build of mui-dev.exe with its matching runtime libraries nearby.
--report-only records baseline deltas without relaxing the normal gate.
"""
import argparse
import ctypes as C
from ctypes import wintypes as W
import json
import os
from pathlib import Path
import re
import subprocess as sp
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
EXAMPLES = ROOT / "mui" / "examples"
FORMATS = {
    "native_studio": (28, 620, [592, 528, 820], {
        "header-left": ("text", "RENDER WORKSPACE"),
        "header-right": ("text", "01 / STUDIO"),
        "title": ("text", "Orbit Studio"),
        "subtitle": ("text", "Frame a shot. Tune the light. Record a take."),
        "art": ("image", None),
        "exposure": ("text", "Exposure"),
        "amount": ("text", "68%"),
        "level": ("slider", None),
        "name-label": ("text", "Scene name"),
        "field": ("textfield", "Nightside"),
        "counter": ("text", "TAKES / 0"),
        "action": ("button", "Record take"),
        "footer": ("text", "LOCAL PREVIEW"),
    }, ["title", "art", "level", "field"], ["header-right", "amount", "action"]),
    "native_rows": (24, 284, [468, 392, 672], {
        "title": ("text", "Publish scene"),
        "name-label": ("text", "Scene name"),
        "field": ("textfield", "Orchard"),
        "revision": ("text", "Revision 0"),
        "action": ("button", "Publish"),
        "footer": ("text", "Orchard / revision 0"),
    }, ["title", "field", "footer"], ["action"]),
    "appearance": (28, 590, [520, 436, 744], {
        "kicker": ("text", "MOCIDA / APPEARANCE"),
        "title": ("text", "Workspace settings"),
        "subtitle": ("text", "Tune the preview, then save a new take."),
        "art": ("image", None),
        "exposure": ("text", "Exposure"),
        "amount": ("text", "68%"),
        "level": ("slider", None),
        "name-label": ("text", "Scene name"),
        "field": ("textfield", "Nightside"),
        "toggle": ("toggle", None),
        "counter": ("text", "Takes: 0"),
        "action": ("button", "Save take"),
    }, ["title", "art", "level", "field", "toggle"], ["amount", "action"]),
    "native_anchors": (12, {497: 321, 320: 210, 801: 585, 440: 235}, [497, 320, 801, 440], {
        "top": ("text", "Top"),
        "left": ("text", "Left"),
        "trailing": ("button", "Trailing"),
        "bottom": ("button", "Bottom 0"),
    }, ["top", "bottom"], ["trailing"]),
    "native_scroll_tabs": (24, {480: 380, 600: 420, 700: 500}, [480, 600, 700], {
        "title": ("text", "Activity log"),
        "tabs": ("tabbar", None),
        "channel": ("text", "Channel: 0"),
        "viewport": ("scroll", None),
        "first": ("button", "Open first entry"),
        "footer": ("text", "Opened: 0"),
    }, ["title", "tabs", "channel", "viewport", "footer"], []),
    "native_controls": (26, 444, [480, 368, 680], {
        "title": ("text", "Scene settings"),
        "field": ("textfield", "Glasshouse"),
        "level": ("slider", None),
        "toggle": ("toggle", None),
        "action": ("button", "Record take"),
    }, ["title", "field", "level", "toggle", "action"], []),
}
BOX = re.compile(r'^(?:\s*)\d+ (\w+)(?:\b.*)? @ (-?\d+),(-?\d+) (\d+)x(\d+)$')
LABEL = re.compile(r'"([^"]*)"')


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def unique(rows, specs, context):
    result = {}
    for key, (kind, label) in specs.items():
        matched = [box for role, text, box in rows if role == kind and (label is None or text == label)]
        require(len(matched) == 1, f"{context}: expected one {key}; got {matched!r} from {rows!r}")
        result[key] = matched[0]
    return result


def environment():
    result = {key: value for key, value in os.environ.items() if not key.upper().startswith(
        ("MOCIDA_", "MOCIDAD_", "MUI_DEV_", "SDL_"))}
    result.update(MOCIDA_WINDOW_HIDDEN="1", MOCIDA_NO_CONSOLE="1")
    return result


def viewport_height(height, width):
    return height[width] if isinstance(height, dict) else height


def sdl_toggle_row(rows):
    """SDL's labeled Toggle is a row of a switch and a caption."""
    switches = [rect for role, _, rect in rows if role == "switch"]
    captions = [rect for role, label, rect in rows if role == "text" and label == "Snap to grid"]
    require(len(switches) == len(captions) == 1, "fixture must have one labeled toggle")
    sw, label = switches[0], captions[0]
    candidates = [box for role, _, box in rows if role == "stack"
                  and all(box[0] <= child[0] and box[1] <= child[1]
                          and child[0] + child[2] <= box[0] + box[2] + 1
                          and child[1] + child[3] <= box[1] + box[3] + 1 for child in (sw, label))]
    require(candidates, f"missing allocated toggle row for {sw}, {label}")
    return ("toggle", "", min(candidates, key=lambda box: box[2] * box[3]))


def check_sdl(exe, sample, widths, height, specs):
    roles = {role for role, _ in specs.values()}
    if "toggle" in roles:
        roles.remove("toggle")
        roles.update(("switch", "stack", "text"))
    roles = sorted(roles)
    lines = []
    for width in widths:
        lines.extend([f"resize {width} {viewport_height(height, width)}", "wait 350", f"log qa-client={width}"])
        lines.extend(f"find type:{role}" for role in roles)
    lines.append("quit")
    with tempfile.TemporaryDirectory(prefix="mocida-layout-") as tmp:
        script = Path(tmp) / "layout.smoke"
        script.write_text("\n".join(lines) + "\n", encoding="utf-8")
        env = environment()
        env["MOCIDA_SCRIPT"] = str(script)
        run = sp.run([str(exe), "--ui-backend", "sdl", str(sample)], cwd=sample.parent,
                     env=env, capture_output=True, timeout=45, creationflags=sp.CREATE_NO_WINDOW)
    log = (run.stderr + run.stdout).decode("utf-8", errors="replace")
    require(run.returncode == 0 and "ui-backend=sdl" in log and "[mocida.script] bye" in log, log)
    renderer = re.search(r"SDL renderer:\s*([\w-]+)", log)
    groups = {}
    target = None
    for line in log.splitlines():
        if not line.startswith("[mocida.script] "):
            continue
        line = line.removeprefix("[mocida.script] ").strip()
        if line.startswith("qa-client="):
            target = groups.setdefault(int(line.partition("=")[2]), [])
        elif target is not None:
            box = BOX.fullmatch(line)
            if box:
                kind, *dims = box.groups()
                label = LABEL.search(line)
                target.append((kind.lower(), label.group(1) if label else "", tuple(map(int, dims))))
    require(set(groups) == set(widths), log)
    if any(role == "toggle" for role, _ in specs.values()):
        for rows in groups.values():
            rows.append(sdl_toggle_row(rows))
    return {w: unique(rows, specs, f"SDL {sample.stem}/{w}") for w, rows in groups.items()}, (
        renderer.group(1) if renderer else "not reported")


class Win32:
    """Every external HWND call that changes a window is preceded by a PID check."""

    def __init__(self, child):
        self.proc = child
        lib = C.windll.user32
        h = W.HWND
        self.visit = C.WINFUNCTYPE(W.BOOL, h, W.LPARAM)
        for name, restype, types in (
            ("SetThreadDpiAwarenessContext", C.c_void_p, [C.c_void_p]),
            ("FindWindowW", h, [W.LPCWSTR, W.LPCWSTR]),
            ("GetWindowThreadProcessId", W.DWORD, [h, C.POINTER(W.DWORD)]),
            ("IsWindowVisible", W.BOOL, [h]),
            ("GetDpiForWindow", W.UINT, [h]),
            ("GetClientRect", W.BOOL, [h, C.POINTER(W.RECT)]),
            ("GetWindowRect", W.BOOL, [h, C.POINTER(W.RECT)]),
            ("MapWindowPoints", C.c_int, [h, h, C.POINTER(W.RECT), W.UINT]),
            ("GetClassNameW", C.c_int, [h, W.LPWSTR, C.c_int]),
            ("GetWindowLongW", W.LONG, [h, C.c_int]),
            ("EnumChildWindows", W.BOOL, [h, self.visit, W.LPARAM]),
            ("SetWindowPos", W.BOOL, [h, h, C.c_int, C.c_int, C.c_int, C.c_int, W.UINT]),
            ("SendMessageTimeoutW", C.c_size_t,
             [h, W.UINT, W.WPARAM, W.LPARAM, W.UINT, W.UINT, C.POINTER(C.c_size_t)]),
            ("PostMessageW", W.BOOL, [h, W.UINT, W.WPARAM, W.LPARAM]),
        ):
            fn = getattr(lib, name)
            fn.restype, fn.argtypes = restype, types
            setattr(self, name, fn)
        self.SetThreadDpiAwarenessContext(-4)  # test thread only, not system scale

    def owns(self, hwnd):
        pid = W.DWORD()
        return (self.proc.poll() is None and hwnd and self.GetWindowThreadProcessId(hwnd, C.byref(pid))
                and pid.value == self.proc.pid)

    def send(self, hwnd, msg, wp=0, lp=0):
        require(self.owns(hwnd), "not a fixture window")
        result = C.c_size_t()
        require(self.SendMessageTimeoutW(hwnd, msg, wp, lp, 2, 2500, C.byref(result)), "message timed out")

    def rect(self, getter, hwnd):
        require(self.owns(hwnd), "not a fixture window")
        box = W.RECT()
        require(getter(hwnd, C.byref(box)), "cannot read fixture geometry")
        return box

    def wait(self, title):
        until = time.monotonic() + 20
        while time.monotonic() < until and self.proc.poll() is None:
            hwnd = self.FindWindowW("Mocida.Native.Controls.v1", title)
            if self.owns(hwnd):
                require(not self.IsWindowVisible(hwnd), "fixture unexpectedly visible")
                self.send(hwnd, 0)  # WM_NULL barrier after host mounting
                return hwnd
            time.sleep(.025)
        raise RuntimeError("fixture did not create a Win32 window")

    def resize(self, hwnd, width, height):
        scale = self.GetDpiForWindow(hwnd) / 96.0
        require(scale > 0 and self.owns(hwnd), "fixture has no DPI")
        client = self.rect(self.GetClientRect, hwnd)
        window = self.rect(self.GetWindowRect, hwnd)
        outer_w = round(width * scale) + window.right - window.left - client.right
        outer_h = round(height * scale) + window.bottom - window.top - client.bottom
        require(self.owns(hwnd) and not self.IsWindowVisible(hwnd), "not a hidden fixture window")
        require(self.SetWindowPos(hwnd, None, 0, 0, outer_w, outer_h, 0x16), "resize failed")
        self.send(hwnd, 0)
        client = self.rect(self.GetClientRect, hwnd)
        require(abs(client.right / scale - width) <= 1 and abs(client.bottom / scale - height) <= 1,
                f"actual Win32 client size is {client.right / scale} × {client.bottom / scale}")
        return scale

    def controls(self, hwnd, scale):
        require(self.owns(hwnd), "not a fixture window")
        children = []

        @self.visit
        def visit(child, _):
            if self.owns(child):
                children.append(child)
            return True

        self.EnumChildWindows(hwnd, visit, 0)
        rows = []
        for child in children:
            kind = C.create_unicode_buffer(128)
            label = C.create_unicode_buffer(1024)
            require(self.GetClassNameW(child, kind, len(kind)), "no control class")
            self.send(child, 0xD, len(label), C.addressof(label))
            role = {
                "edit": "textfield",
                "msctls_trackbar32": "slider",
                "systabcontrol32": "tabbar",
                "static": (
                    "scroll" if self.GetWindowLongW(child, -16) & 0x00200000
                    else "text" if label.value else "image"
                ),
                "button": "toggle" if label.value == "Snap to grid" else "button",
            }.get(kind.value.lower())
            if role is None:
                continue
            box = self.rect(self.GetWindowRect, child)
            self.MapWindowPoints(None, hwnd, C.byref(box), 2)
            dims = tuple(round(v / scale, 3) for v in (
                box.left, box.top, box.right - box.left, box.bottom - box.top))
            rows.append((role, label.value, dims))
        return rows


def check_native(exe, sample, widths, height, specs):
    title = re.search(r'\btitle:\s*"([^"]+)"', sample.read_text(encoding="utf-8")).group(1)
    select = [] if exe.name.lower() == "mui-native.exe" else ["--ui-backend", "native"]
    with sp.Popen([str(exe), *select, str(sample)], cwd=sample.parent,
                  env=environment(), stdout=sp.PIPE, stderr=sp.STDOUT,
                  creationflags=sp.CREATE_NO_WINDOW) as child:
        host = Win32(child)
        result = {}
        try:
            window = host.wait(title)
            for width in widths:
                scale = host.resize(window, width, viewport_height(height, width))
                result[width] = unique(host.controls(window, scale), specs, f"Win32 {sample.stem}/{width}")
            require(host.owns(window) and host.PostMessageW(window, 0x10, 0, 0), "cannot close own window")
            log = child.communicate(timeout=8)[0].decode("utf-8", errors="replace")
            require(child.returncode == 0 and "ui-backend=win32" in log and "ui-backend=sdl" not in log, log)
            return result, scale
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=8)


def check(exe, name, epsilon, native_exe=None):
    pad, height, widths, specs, stretch, trailing = FORMATS[name]
    sample = EXAMPLES / (name + ".mui")
    sdl, renderer = check_sdl(exe, sample, widths, height, specs)
    native, scale = check_native(native_exe or exe, sample, widths, height, specs)
    differences = []
    for w in widths:
        for key in specs:
            a, b = native[w][key], sdl[w][key]
            slots = [round(abs(x - y), 3) for x, y in zip(a, b)]
            if max(slots) > epsilon:
                differences.append({"width": w, "control": key, "native": a, "sdl": b, "delta": slots})
        for host, boxes in (("Win32", native[w]), ("SDL", sdl[w])):
            if name == "native_scroll_tabs":
                if abs(boxes["viewport"][3] - 132) > epsilon:
                    differences.append(
                        {"width": w, "host": host, "control": "viewport", "anchor": "fixed height"}
                    )
            if name == "native_anchors":
                h = viewport_height(height, w)
                top_y = boxes["top"][1]
                bottom_y, bottom_h = boxes["bottom"][1], boxes["bottom"][3]
                left_y, left_h = boxes["left"][1], boxes["left"][3]
                trailing_y, trailing_h = boxes["trailing"][1], boxes["trailing"][3]
                for anchor, offset in (
                    ("top", top_y - pad),
                    ("bottom", bottom_y + bottom_h + pad - h),
                    ("bottom aligned row", left_y + left_h - trailing_y - trailing_h),
                ):
                    if abs(offset) > epsilon:
                        differences.append({"width": w, "host": host, "anchor": anchor, "delta": offset})
            for key in stretch:
                x, _, width, _ = boxes[key]
                if abs(x - pad) > epsilon or abs(x + width + pad - w) > epsilon:
                    differences.append({"width": w, "control": key, "host": host, "anchor": "stretch"})
            for key in trailing:
                x, _, width, _ = boxes[key]
                if abs(x + width + pad - w) > epsilon:
                    differences.append({"width": w, "control": key, "host": host, "anchor": "trailing"})
    return {"scene": name, "native_dpi_scale": scale, "sdl_renderer": renderer,
            "widths": widths, "height": height, "compared_boxes": len(widths) * len(specs),
            "native": native, "sdl": sdl, "differences": differences}


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("mui_dev", type=Path)
    args.add_argument("--scene", choices=FORMATS, action="append")
    args.add_argument("--native-exe", type=Path, help="optional SDL-free mui-native.exe for Win32")
    args.add_argument("--report-only", action="store_true")
    ns = args.parse_args()
    require(os.name == "nt", "Win32 layout proof requires Windows")
    exe = ns.mui_dev.resolve(strict=True)
    require(exe.name.lower() == "mui-dev.exe", "expected the released mui-dev.exe")
    native_exe = ns.native_exe.resolve(strict=True) if ns.native_exe else None
    require(native_exe is None or native_exe.name.lower() == "mui-native.exe",
            "--native-exe must point to mui-native.exe")
    result = [check(exe, scene, 1.0, native_exe) for scene in (ns.scene or FORMATS)]
    print(json.dumps(result, indent=2))
    return int(not ns.report_only and any(row["differences"] for row in result))


if __name__ == "__main__":
    raise SystemExit(main())
