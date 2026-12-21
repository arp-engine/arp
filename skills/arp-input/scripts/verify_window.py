"""Exercise a controls or component project's hidden window through its Win32 queue."""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import subprocess
import sys
import threading


def probe_window(pid, title_text):
    user = ctypes.WinDLL("user32", use_last_error=True)
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user.EnumWindows.argtypes = [callback, wintypes.LPARAM]
    user.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user.IsWindowVisible.argtypes = [wintypes.HWND]
    windows = []

    def owned(handle):
        owner = wintypes.DWORD()
        return user.GetWindowThreadProcessId(handle, ctypes.byref(owner)) and owner.value == pid

    @callback
    def visit(handle, _):
        if owned(handle) and not user.IsWindowVisible(handle):
            title = ctypes.create_unicode_buffer(128)
            user.GetWindowTextW(handle, title, len(title))
            if title.value == title_text:
                windows.append(handle)
        return True

    if not user.EnumWindows(visit, 0) or len(windows) != 1:
        raise ValueError("ARP-INPUT-PROBE-WINDOW")

    def post(message, key=0, flags=0):
        if not owned(windows[0]) or not user.PostMessageW(windows[0], message, key, flags):
            raise ValueError("ARP-INPUT-PROBE-POST")

    return post


def check(exe, wrong_key, component=False, step=1):
    # Do not use global keyboard input, focus switching or desktop-wide key hooks.
    args = ["--drive", "window"] if component else ["--window-probe"]
    with subprocess.Popen([exe, *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, creationflags=subprocess.CREATE_NO_WINDOW) as process:
        timer = threading.Timer(20, process.kill)
        timer.start()
        try:
            if json.loads(process.stdout.readline()) != {"ready": True}:
                raise ValueError("ARP-INPUT-PROBE-READY")
            post = probe_window(process.pid, "ARP Pilot Probe" if component else "ARP Controls Probe")
            frames = {}

            def expect(label, expected):
                process.stdin.write("\n")
                process.stdin.flush()
                state = json.loads(process.stdout.readline())
                if state != expected:
                    raise ValueError(f"ARP-INPUT-PROBE-STATE {label}: {state}")
                frames[label] = state

            def tick(label, pressed=0, held=0, released=0, cancelled=0, gained=0):
                expect(label, dict(pressed=pressed, held=held, released=released,
                                   cancelled=cancelled, focusGained=gained))

            down, up, focus, blur = 0x0100, 0x0101, 0x0007, 0x0008
            right = 0x27  # VK_RIGHT, extended key
            extended = 1 | (1 << 24)
            previous, transition = 1 << 30, 1 << 31
            if component:
                space = 0x20
                def pilot(label, x, pin, consumed=0, mark=0, lost=0):
                    expect(label, dict(player=x, camera=x, pin=pin, consumed=consumed,
                                       mark=mark, lost=lost, menu=0))
                # The press dismisses the menu. Its repeat and release still belong to UI.
                post(down, space, 1)
                pilot("resume", 0, 0, consumed=1)
                post(down, space, 1 | previous)
                pilot("repeat", 0, 0, consumed=1)
                post(up, space, 1 | previous | transition)
                pilot("release", 0, 0, consumed=1)
                post(down, ord("D"), 1)
                post(down, ord("K") if wrong_key else space, 1)
                pilot("mark", step, step, mark=1)
                post(down, space, 1 | previous)
                pilot("held", 2 * step, step)
                post(blur)
                pilot("lost", 2 * step, step, lost=1)
                post(focus)
                pilot("regained", 2 * step, step)
                post(down, space, 1)
                pilot("newPress", 2 * step, 2 * step, mark=1)
            else:
                post(down, ord("D"), 1)
                post(up, ord("D"), 1 | previous | transition)
                tick("original")
                post(down, ord("D") if wrong_key else right, 1 if wrong_key else extended)
                tick("pressed", 1, 1)
                post(down, right, extended | previous)
                tick("repeat", held=1)
                post(blur)
                tick("lost", released=1, cancelled=1)
                post(focus)
                tick("regained", gained=1)
                post(down, right, extended)
                tick("newPress", 1, 1)
                post(up, right, extended | previous | transition)
                tick("released", released=1)
            process.stdin.close()
            if process.wait() != 0:
                raise ValueError("ARP-INPUT-PROBE-EXIT")
            return {"type": "arp.window-pilot/1" if component else "arp.window-input/1", "frames": frames}
        finally:
            timer.cancel()
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--wrong-key", action="store_true")
    parser.add_argument("--component", action="store_true", help="Test component --drive window")
    parser.add_argument("--step", type=int, help="Expected positive integer displacement per component tick")
    options = parser.parse_args()
    if options.step is not None and (not options.component or options.step <= 0):
        parser.error("--step requires --component and a positive integer")
    if options.component and options.exe is None:
        parser.error("--component requires --exe")
    exe = options.exe or Path(__file__).resolve().parents[1] / "tools/arp_input_controls.exe"
    if sys.platform != "win32":
        raise SystemExit("ARP-INPUT-PROBE-WINDOWS")
    try:
        print(json.dumps(check(exe.resolve(), options.wrong_key, options.component, options.step or 1)))
    except (OSError, ValueError) as error:
        raise SystemExit(f"ARP-INPUT-PROBE-FAILED {error}") from error
