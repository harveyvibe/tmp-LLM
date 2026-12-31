"""Windows desktop integration test. Requires completed TempLLM onboarding."""
import ctypes as c
import os
import subprocess
import sys
import time
import uuid

user = c.windll.user32
exe = os.path.abspath(sys.argv[1])
env = dict(os.environ, TEMPLLM_INSTANCE=uuid.uuid4().hex)


def windows(window_class="TempLlmPopupWindowClass"):
    result = set()
    hwnd = 0
    while True:
        hwnd = user.FindWindowExW(0, hwnd, window_class, None)
        if not hwnd:
            return result
        pid = c.c_ulong()
        user.GetWindowThreadProcessId(hwnd, c.byref(pid))
        if pid.value == app.pid and user.IsWindowVisible(hwnd):
            result.add(hwnd)


def expect(count):
    for _ in range(180):
        found = windows()
        if len(found) == count:
            return found
        time.sleep(0.05)
    raise AssertionError(f"expected {count} visible windows, got {len(found)}")


def prompt(hwnd, text=None):
    edit = user.GetDlgItem(hwnd, 116)
    assert edit
    if text is not None:
        user.SendMessageW(edit, 12, 0, text)
    buf = c.create_unicode_buffer(256)
    user.SendMessageW(edit, 13, len(buf), buf)
    return buf.value


app = subprocess.Popen([exe, "--background"], env=env)
try:
    for _ in range(300):
        host = user.FindWindowW("TempLlmHostMessageWindow" + env["TEMPLLM_INSTANCE"], None)
        if host:
            break
        time.sleep(0.05)
    assert host
    subprocess.run([exe], env=env, check=True, timeout=25)
    first, = expect(1)
    assert prompt(first, "draft A") == "draft A"
    subprocess.run([exe], env=env, check=True, timeout=25)
    second, = expect(2) - {first}
    assert prompt(second) == ""
    assert prompt(second, "draft B") == "draft B"
    assert prompt(first) == "draft A"
    print("Two launches, two independent drafts")
    user.PostMessageW(host, 0x312, 1, 0)  # WM_HOTKEY, Open popup
    third, = expect(3) - {first, second}
    assert prompt(third) == ""
    user.PostMessageW(second, 0x10, 0, 0)  # WM_CLOSE
    assert expect(2) == {first, third}
    assert prompt(first) == "draft A"
    print("Hotkey opened a third window, closing B preserved A and C")
    for hwnd in (first, third):
        user.PostMessageW(hwnd, 0x10, 0, 0)
    expect(0)
    subprocess.run([exe], env=env, check=True, timeout=25)
    fresh, = expect(1)
    assert prompt(fresh) == ""
    print("Reopening after closing all chats starts blank")

    # Deliver both releases of one double-click, then wait for the host to process them.
    for event in (0x202, 0x203, 0x202):
        user.SendMessageW(host, 0x8000 + 50, 1, event)
    assert len(windows()) == 2
    print("Tray double-click added exactly one window")

    for _ in range(2):
        user.PostMessageW(host, 0x111, 2004, 0)  # WM_COMMAND, Settings
        time.sleep(0.4)
        user.SendMessageW(host, 0, 0, 0)
    dialog, = windows("TempLlmSettingsDialogClass")
    other, = windows() - {user.GetWindow(dialog, 4)}  # GW_OWNER
    user.PostMessageW(user.GetDlgItem(other, 116), 0x100, 0x1B, 0)  # Esc
    time.sleep(0.3)
    print("Esc in other chat: visible chats", len(windows()), "dialogs", len(windows("TempLlmSettingsDialogClass")))
    assert dialog in windows("TempLlmSettingsDialogClass")
    assert other not in windows()
    user.PostMessageW(dialog, 0x10, 0, 0)
    print("Repeated Settings commands opened one dialog")
finally:
    subprocess.run([exe, "--quit"], env=env, timeout=12, check=True)
    app.wait(timeout=5)
