"""Tests compAInion Setup: silent runs, the window, and everything that can go wrong. Needs the waifu_setup_test and waifu_setup_pack targets.

    python tools/test_setup.py            all tests, several at a time
    python tools/test_setup.py update     only those with "update" in their name

Every test works in a folder of its own. The real install, registry entries, shortcuts and data are never touched.
"""
from concurrent.futures import ThreadPoolExecutor
import ctypes
from ctypes import wintypes
import subprocess
import sys
from threading import Lock
import time
import traceback

from setup_harness import *

tests = []
packer = ThreadPoolExecutor(2)


def test(function):
    tests.append(function)
    return function


def same(actual, expected, what="value"):
    if actual != expected:
        raise AssertionError(f"{what}: expected {str(expected)[:300]}, got {str(actual)[:300]}")


packed = {}  # Packing takes longest, so tests share what they don't change.
packing = Lock()
shared = Path(tempfile.mkdtemp(prefix="setup-packed-"))


def with_app(s, version="1.0.0", extra=None, name="Setup.exe"):
    key = (version, *sorted((k, len(v), v[:16]) for k, v in (extra or {}).items()))
    with packing:
        job = packed.get(key)
        if not job:
            folder = shared / str(len(packed))
            job = packed[key] = packer.submit(lambda: (lambda files: (pack(folder / "app", version, folder / "Setup.exe"), files))(make_app(folder / "app", version, extra)))
    exe, files = job.result()
    return Path(shutil.copy(exe, s.root / name)), files


def app_files(s, folder=None):
    own = ("Uninstall.exe", "installed-files.txt")
    return {k: v for k, v in s.files(folder).items() if k not in own}


def hold(path):
    """Opens a file the way a virus scan does, so nobody else can move it."""
    kernel = ctypes.WinDLL("kernel32")
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    assert handle != wintypes.HANDLE(-1).value
    return lambda: kernel.CloseHandle(handle)


def uninstalled(s, seconds=20):
    until(lambda: not s.value(ENTRY, "DisplayName") and not s.inside(), seconds, "the uninstall")


# ----- Without a window ------------------------------------------------------------------------------------
@test
def silent_install_and_uninstall(s):
    exe, files = with_app(s)
    same(s.silent(exe).returncode, 0, "code")
    same(app_files(s), files, "files")
    same(s.value(ENTRY, "DisplayVersion"), "1.0.0")
    same(s.value(ENTRY, "InstallLocation"), str(s.default) + "\\")
    same(s.value(ENTRY, "EstimatedSize"), sum(map(len, files.values())) // 1024)
    assert s.menu.exists() and not s.desktop.exists() and not s.value(RUN, "compAInion")
    assert (s.default / "Uninstall.exe").stat().st_size < 3 << 20
    s.silent(s.default / "Uninstall.exe")
    uninstalled(s)
    until(lambda: not s.default.exists(), 5, "the folder to go")
    assert not s.menu.exists()


@test
def silent_options_and_other_folder(s):
    exe, files = with_app(s)
    folder = s.root / "Ünïcode & spaces" / "She lives here"
    same(s.silent(exe, "--folder", folder, "--desktop-shortcut", "--start-with-windows").returncode, 0)
    same(app_files(s, folder), files)
    same(s.value(RUN, "compAInion"), f'"{folder}\\build\\Release\\compAInion.exe" --startup')
    assert s.desktop.exists()
    s.silent(folder / "Uninstall.exe")
    uninstalled(s)
    until(lambda: not folder.exists(), 5, "the folder to go")
    assert not s.desktop.exists() and not s.value(RUN, "compAInion")


@test
def update_keeps_what_people_made(s):
    old, _ = with_app(s, "1.0.0", {"old/only here.txt": b"old", "shared.txt": b"1"}, "Old.exe")
    new, files = with_app(s, "1.1.0", {"shared.txt": b"2", "new/one.txt": b"new"}, "New.exe")
    same(s.silent(old, "--desktop-shortcut").returncode, 0)
    s.desktop.unlink()  # Deleted by hand, so an update doesn't bring it back.
    mine = {"build/voice-chat/deepseek.key": b"mine", "build/stt-models/model.bin": b"speech", "notes.txt": b"notes", "old/my file.txt": b"mine too"}
    for name, content in mine.items():
        (s.default / name).parent.mkdir(parents=True, exist_ok=True)
        (s.default / name).write_bytes(content)
    same(s.silent(new).returncode, 0)
    same(app_files(s), files | mine)
    same(s.value(ENTRY, "DisplayVersion"), "1.1.0")
    assert not s.desktop.exists()
    same(s.silent(old).returncode, 5, "an older version")
    same(app_files(s), files | mine)
    s.silent(s.default / "Uninstall.exe")
    uninstalled(s)
    left = {k: v for k, v in mine.items() if "stt-models" not in k}
    until(lambda: s.files() == left, 5, f"only the own files to be left, not {list(s.files())}")
    # A new install picks the kept keys up again.
    same(s.silent(new).returncode, 0)
    same(app_files(s), files | left)


@test
def update_from_the_earlier_installer(s):
    new, files = with_app(s, "1.1.0")
    make_app(s.default, "0.8.0", {"unins000.exe": b"x", "unins000.dat": b"x"})
    s.set_value(ENTRY, "InstallLocation", str(s.default) + "\\")
    s.set_value(ENTRY, "DisplayVersion", "0.8.0")
    s.set_value(ENTRY, "Inno Setup: App Path", str(s.default))
    same(s.silent(new).returncode, 0)
    same(app_files(s), files)
    assert (s.default / "Uninstall.exe").exists()
    same(s.value(ENTRY, "Inno Setup: App Path"), None)
    same(s.value(ENTRY, "UninstallString"), f'"{s.default}\\Uninstall.exe"')


@test
def uninstall_with_data(s):
    exe, _ = with_app(s)
    same(s.silent(exe).returncode, 0)
    for place in (s.default / "build/voice-chat/fish.key", s.profile / "WaifuAI/characters.json", s.profile / "Other/kept.txt"):
        place.parent.mkdir(parents=True, exist_ok=True)
        place.write_text("x")
    s.silent(s.default / "Uninstall.exe", "--delete-data")
    uninstalled(s)
    until(lambda: not s.default.exists(), 5, "the folder to go")
    assert not (s.profile / "WaifuAI").exists() and (s.profile / "Other/kept.txt").exists()


@test
def others_keep_their_shortcuts(s):
    exe, _ = with_app(s)
    same(s.silent(exe).returncode, 0)
    s.set_value(RUN, "compAInion", '"C:\\elsewhere\\compAInion.exe" --startup')
    script = f"$l=(New-Object -ComObject WScript.Shell).CreateShortcut('{s.desktop}'); $l.TargetPath='C:\\Windows\\notepad.exe'; $l.Save()"
    subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True)
    s.silent(s.default / "Uninstall.exe")
    uninstalled(s)
    assert s.desktop.exists()
    same(s.value(RUN, "compAInion"), '"C:\\elsewhere\\compAInion.exe" --startup')


@test
def never_removes_a_folder_that_is_not_an_install(s):
    exe, _ = with_app(s)
    source = s.root / "source code"
    files = make_app(source, "1.0.0")
    same(s.silent(exe, "--uninstall", "--folder", source, "--delete-data").returncode, 5)
    same(s.files(source), files)


@test
def refuses_a_folder_with_the_same_files(s):
    exe, _ = with_app(s)
    s.default.mkdir(parents=True)
    (s.default / "README.md").write_text("mine")
    same(s.silent(exe).returncode, 5)
    same(s.files(), {"README.md": b"mine"})


@test
def damaged_downloads(s):
    exe, _ = with_app(s)
    data = exe.read_bytes()
    for name, content in {"short": data[:-5000], "half": data[:len(data) // 2], "flipped": data[:-1000000] + bytes([data[-1000000] ^ 1]) + data[-999999:]}.items():
        broken = s.root / (name + ".exe")
        broken.write_bytes(content)
        same(s.silent(broken).returncode, 4, name)
        assert not s.default.exists(), name
        same(s.value(ENTRY, "DisplayName"), None)


@test
def a_signature_behind_the_files_is_fine(s):
    exe, files = with_app(s)
    signed = s.root / "Signed.exe"
    signed.write_bytes(exe.read_bytes() + b"\0" * 9000)
    same(s.silent(signed).returncode, 0)
    same(app_files(s), files)


@test
def no_space(s):
    exe, _ = with_app(s)
    (s.root / "free-mb.txt").write_text("20")
    same(s.silent(exe).returncode, 3)
    assert not s.default.exists()


@test
def app_is_open(s):
    exe, files = with_app(s)
    same(s.silent(exe).returncode, 0)
    app = subprocess.Popen([s.default / "build/Release/compAInion.exe", "-t", "127.0.0.1"], stdout=subprocess.DEVNULL)
    same(s.silent(exe).returncode, 2)
    assert app.poll() is None
    same(s.silent(exe, "--close-app").returncode, 0)
    assert app.poll() is not None
    same(app_files(s), files)


@test
def locked_file_puts_the_old_version_back(s):
    old, files = with_app(s, "1.0.0", {"gone.txt": b"1"}, "Old.exe")
    new, _ = with_app(s, "1.1.0", None, "New.exe")
    same(s.silent(old).returncode, 0)
    before = s.files()
    release = hold(s.default / "tools/voice_chat.py")
    same(s.silent(new).returncode, 1)
    release()
    same(s.files(), before)
    same(s.value(ENTRY, "DisplayVersion"), "1.0.0")
    assert not [p for p in s.default.iterdir() if p.name.startswith(".setup")]
    same(s.silent(new).returncode, 0)


@test
def cut_off_in_the_middle_of_copying(s):
    exe, files = with_app(s)
    process = subprocess.Popen([exe, "--silent"], env=s.env)
    until(lambda: (s.default / ".setup-new").exists(), 10, "copying to start")
    process.kill()
    process.wait()
    same(s.silent(exe).returncode, 0)
    same(app_files(s), files)
    assert not (s.default / ".setup-new").exists()


# ----- In the window -------------------------------------------------------------------------------------------
@test
def window_install_with_options_and_keys(s):
    exe, files = with_app(s)
    w = s.open(exe)
    w.wait("welcome")
    w.press("Options")
    w.wait("options")
    w.press("Desktop shortcut")  # Off
    w.press("Start with Windows")  # On
    w.press("Install")
    w.wait("keys")
    w.press("Save")  # Nothing to save yet.
    w.look()
    same(w.screen, "keys")
    w.press("Paste it here")
    w.type("short")
    w.press("Save")
    same(w.look(), "keys", "a key that is too short")
    w.press("Paste it here")
    w.key(0x23)  # End
    w.type("-but-now-long-enough")
    w.press("Save")
    w.wait("done")
    same(app_files(s), files | {"build/voice-chat/deepseek.key": b"short-but-now-long-enough\n"})
    assert not s.desktop.exists() and s.value(RUN, "compAInion")
    w.key(0x0D)  # Enter wakes her up.
    same(w.gone(), 0)


@test
def window_cancel_leaves_nothing(s):
    exe, _ = with_app(s)
    (s.root / "slow").touch()
    w = s.open(exe)
    w.wait("welcome")
    w.press("Install")
    until(lambda: w.look() == "working" and w.progress > 0, 10, "copying")
    w.close()
    w.wait("stop")
    before = w.progress
    time.sleep(0.4)
    w.look()
    assert w.progress - before < 0.35, "It went on while asking"
    w.press("Stop")
    same(w.gone(), 0)
    assert not s.default.exists() and not s.default.parent.exists()


@test
def window_keep_going_after_asking(s):
    exe, files = with_app(s)
    (s.root / "slow").touch()
    w = s.open(exe)
    w.wait("welcome")
    w.press("Install")
    until(lambda: w.look() == "working" and w.progress > 0, 10, "copying")
    w.key(0x1B)
    w.wait("stop")
    w.press("Keep going")
    w.wait("keys")
    same(app_files(s), files)
    w.press("Later")
    w.wait("done")
    w.close()
    same(w.gone(), 0)


@test
def window_update_while_she_is_open(s):
    old, _ = with_app(s, "1.0.0", None, "Old.exe")
    new, files = with_app(s, "1.1.0", None, "New.exe")
    same(s.silent(old).returncode, 0)
    app = subprocess.Popen([s.default / "build/Release/compAInion.exe", "-t", "127.0.0.1"], stdout=subprocess.DEVNULL)
    w = s.open(new)
    w.wait("welcome")
    w.press("Update")
    w.wait("running")
    w.press("Back")
    w.wait("welcome")
    assert app.poll() is None
    w.press("Update")
    w.wait("running")
    w.press("Close and continue")
    w.wait("done")
    assert app.poll() is not None
    same(app_files(s), files)


@test
def window_no_space_then_enough(s):
    exe, files = with_app(s)
    (s.root / "free-mb.txt").write_text("30")
    w = s.open(exe)
    w.wait("welcome")
    w.press("Install")
    w.wait("space")
    (s.root / "free-mb.txt").write_text("3000")
    w.press("Check again")
    w.wait("keys")
    same(app_files(s), files)


@test
def window_failure_then_try_again(s):
    old, _ = with_app(s, "1.0.0", None, "Old.exe")
    new, files = with_app(s, "1.1.0", None, "New.exe")
    same(s.silent(old).returncode, 0)
    release = hold(s.default / "README.md")
    w = s.open(new)
    w.wait("welcome")
    w.press("Update")
    w.wait("failed")
    same((s.default / "tools/voice_chat.py").read_bytes(), b"VERSION = '1.0.0'\n")
    release()
    w.press("Try again")
    w.wait("done")
    same(app_files(s), files)


@test
def window_repair_then_uninstall(s):
    exe, files = with_app(s)
    same(s.silent(exe).returncode, 0)
    (s.default / "tools/voice_chat.py").unlink()
    (s.default / "README.md").write_text("broken")
    w = s.open(exe)
    w.wait("installed")
    w.press("Repair")
    w.wait("done")
    same(app_files(s), files)
    w.close()
    w.gone()
    w = s.open(exe)
    w.wait("installed")
    w.press("Uninstall")
    w.wait("remove")
    w.press("Keep her")
    w.wait("installed")
    w.press("Uninstall")
    w.wait("remove")
    w.press("Uninstall")
    w.wait("removed")
    assert not s.default.exists()


@test
def window_uninstaller_from_her_folder(s):
    exe, _ = with_app(s)
    same(s.silent(exe).returncode, 0)
    (s.profile / "WaifuAI").mkdir()
    subprocess.Popen([s.default / "Uninstall.exe"], env=s.env).wait(10)

    class Copy(Setup):
        def __init__(self):
            self.sandbox = s
            found = until(s.inside, 10, "the copy to start")
            self.process = type("Found", (), {"pid": found[0]})
            self.handle = until(self.find, 10, "its window")

    w = Copy()
    w.wait("remove")
    w.press("Delete my data too")
    w.press("Uninstall")
    w.wait("removed")
    assert not s.default.exists() and not (s.profile / "WaifuAI").exists()
    w.press("Close")
    until(lambda: not s.inside(), 10, "it to close")
    same(s.silent(exe).returncode, 0)  # Cleans the copy up.
    assert not list(s.temp.iterdir()), list(s.temp.iterdir())


@test
def window_newer_version_is_installed(s):
    old, _ = with_app(s, "1.0.0", None, "Old.exe")
    new, _ = with_app(s, "1.10.0", None, "New.exe")
    same(s.silent(new).returncode, 0)
    w = s.open(old)
    w.wait("installed")
    assert "Repair" not in w.controls and "Uninstall" not in w.controls, w.controls


@test
def window_stays_alive_behind_the_folder_dialog(s):
    exe, files = with_app(s)
    w = s.open(exe)
    w.wait("welcome")
    w.press("Options")
    w.wait("options")
    w.press("Change")

    def dialog():
        handle = None
        while handle := user32.FindWindowExW(None, handle, "#32770", "Where should she live?"):
            owner = ctypes.c_ulong()
            user32.GetWindowThreadProcessId(handle, ctypes.byref(owner))
            if owner.value == w.process.pid and user32.IsWindowVisible(ctypes.c_void_p(handle)):
                return handle

    handle = until(dialog, 10, "the folder dialog")
    same(w.look(), "options")  # It still draws.
    user32.PostMessageW(handle, 0x111, 2, 0)  # Cancel
    until(lambda: not dialog(), 10, "the dialog to close")
    w.press("Install")
    w.wait("keys")
    same(app_files(s), files)


@test
def window_damaged_download(s):
    exe, _ = with_app(s)
    broken = s.root / "Broken.exe"
    broken.write_bytes(exe.read_bytes()[:-100])
    w = s.open(broken)
    w.wait("broken")
    w.press("Close")
    same(w.gone(), 0)


def run(function):
    start = time.monotonic()
    try:
        with Sandbox() as s:
            function(s)
        problem = None
    except Exception:
        problem = traceback.format_exc()
    print(f"{'FAIL' if problem else 'ok  '} {function.__name__} ({time.monotonic() - start:.1f} s)", *([problem] if problem else []), flush=True)
    return problem is None


if __name__ == "__main__":
    chosen = [t for t in tests if not sys.argv[1:] or any(word in t.__name__ for word in sys.argv[1:])]
    with ThreadPoolExecutor(5) as pool:
        results = list(pool.map(run, chosen))
    shutil.rmtree(shared, ignore_errors=True)
    print(f"{sum(results)} of {len(results)} passed")
    sys.exit(not all(results))
