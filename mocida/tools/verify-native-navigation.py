#!/usr/bin/env python3
"""Use HWND messages to check native Radio, NavBar and Link state without desktop input."""
from pathlib import Path
import argparse
import ctypes as C
import os
import runpy
import subprocess as SP

TOOLS = Path(__file__).resolve().parent
SAMPLES = TOOLS.parents[1] / "mui" / "examples"
helpers = runpy.run_path(str(TOOLS / "verify-ui-layout.py"))
Win32, require, environment = (helpers[key] for key in ("Win32", "require", "environment"))


def controls(host, root):
    result = {}
    require(host.owns(root), "unknown fixture window")

    @host.visit
    def each(child, _):
        if host.owns(child):
            label = C.create_unicode_buffer(256)
            host.send(child, 0x000D, len(label), C.addressof(label))
            if label.value:
                require(label.value not in result, f"duplicate label: {label.value}")
                result[label.value] = child
        return True

    host.EnumChildWindows(root, each, 0)
    return result


def read(host, child):
    label = C.create_unicode_buffer(256)
    host.send(child, 0x000D, len(label), C.addressof(label))
    return label.value


def sample(exe, fixture, title, actions):
    with SP.Popen([str(exe), fixture + ".mui"], cwd=SAMPLES, env=environment(),
                  stdout=SP.PIPE, stderr=SP.STDOUT, encoding="utf-8", errors="replace",
                  creationflags=SP.CREATE_NO_WINDOW) as proc:
        try:
            host = Win32(proc)
            window = host.wait(title)
            actions(host, window, controls(host, window))
            require(host.owns(window) and host.PostMessageW(window, 0x0010, 0, 0), "cannot close test host")
            log = proc.communicate(timeout=8)[0]
            require(proc.returncode == 0 and "mui-native: ui-backend=win32" in log and "ui-backend=sdl" not in log, log)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=8)


def radio_actions(host, window, by_name):
    state = by_name["Scope local / mode 1"]
    host.send(by_name["Local"], 0x0100, 0x27)  # Right
    require(read(host, state) == "Scope remote / mode 1", "radio arrows didn't update the string signal")
    host.send(by_name["Draft"], 0x00F5)  # BM_CLICK
    require(read(host, state) == "Scope remote / mode 0", "click didn't update the independent integer group")
    host.send(by_name["Remote"], 0x0100, 0x27)
    require(read(host, state) == "Scope local / mode 0", "radio selection didn't wrap within its group")


def switch_actions(host, window, by_name):
    state = by_name["Live preview / changes: 0"]
    switches = []

    @host.visit
    def find_switch(child, _):
        if host.owns(child):
            name = C.create_unicode_buffer(64)
            host.GetClassNameW(child, name, len(name))
            if name.value.lower() == "button" and child != by_name["Enable preview"]:
                switches.append(child)
        return True

    host.EnumChildWindows(window, find_switch, 0)
    require(len(switches) == 1, "expected one stock switch")
    host.send(switches[0], 0x00F5)
    require(read(host, state) == "Live preview / changes: 1", "Switch action did not fire")
    host.send(switches[0], 0x00F5)
    host.send(by_name["Enable preview"], 0x00F5)
    checked = C.c_size_t()
    require(host.owns(switches[0]) and host.SendMessageTimeoutW(
        switches[0], 0x00F0, 0, 0, 2, 2500, C.byref(checked)), "cannot read Switch state")
    require(checked.value == 1 and read(host, state) == "Live preview / changes: 2",
            "programmatic Switch update fired another action or failed to update the track")


def link_actions(host, window, by_name):
    state = by_name["Guide / home / index / visits 0"]
    host.send(by_name["Installation"], 0x0100, 0x0D)  # Enter
    require(read(host, state) == "Guide / docs / install / visits 1", "Enter didn't route the docs link")
    host.send(by_name["Engine API"], 0x00F5)
    require(read(host, state) == "Guide / docs / packages / visits 2", "API link didn't apply the docs alias")
    require("Mocida on GitHub" in by_name, "missing external link")


def navigation_actions(host, window, by_name):
    state = by_name["Page overview / index 0 / brand 0 / menu 0"]
    menu = by_name["Menu"]
    before = host.rect(host.GetWindowRect, menu)
    scale = host.resize(window, 740, 190)
    after = host.rect(host.GetWindowRect, menu)
    require(abs((after.left - before.left) / scale - 100) <= 1, "menu lost its trailing anchor on resize")
    host.send(by_name["Library"], 0x00F5)
    require(read(host, state) == "Page library / index 1 / brand 0 / menu 0", "route and selected index diverged")
    host.send(by_name["Library"], 0x0100, 0x27)
    require(read(host, state) == "Page settings / index 2 / brand 0 / menu 0", "navigation arrow didn't change route")
    host.send(by_name["Range Lab"], 0x00F5)
    host.send(menu, 0x00F5)
    require(read(host, state) == "Page settings / index 2 / brand 1 / menu 1", "brand and menu actions aren't independent")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path, help="Standalone mui-native.exe")
    args = parser.parse_args()
    exe = args.exe.resolve(strict=True)
    require(os.name == "nt" and exe.name.lower() == "mui-native.exe", "use the standalone Windows executable")
    sample(exe, "native_radio_choices", "Mocida - Radio choices", radio_actions)
    sample(exe, "native_navigation_actions", "Mocida - Navigation actions", navigation_actions)
    sample(exe, "native_switch", "Mocida - Switch", switch_actions)
    sample(exe, "native_links", "Mocida - Guide links", link_actions)
    print("Win32: Switch, independent radio signals, docs links, route, brand and menu actions passed")
