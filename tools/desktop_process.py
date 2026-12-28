"""Bounded subprocess capture shared by the shell and agent tools."""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
from time import monotonic


# Where people's own programs are. An app opened from Finder only gets the system's folders in PATH.
TOOL_FOLDERS = ("~/.local/bin", "/opt/homebrew/bin", "/opt/homebrew/sbin", "/usr/local/bin")


def tool_path(path=None):
    """PATH as a terminal on a Mac has it. On Windows, apps get all of it already."""
    path = os.environ.get("PATH", "") if path is None else path
    if sys.platform == "win32":
        return path
    folders = [folder for folder in path.split(os.pathsep) if folder]
    return os.pathsep.join(dict.fromkeys(folders + [os.path.expanduser(folder) for folder in TOOL_FOLDERS]))


def end_group(child):
    """Stops the program and everything it started, which share a process group of their own."""
    try:
        os.killpg(child.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass


def run_process(argv, cwd, env, timeout, cancelled, *, output_limit=12000, input_text=None):
    windows = sys.platform == "win32"
    if windows:
        import msvcrt

    with tempfile.TemporaryFile() as prompt:
        if input_text is not None:
            prompt.write(input_text.encode("utf-8"))
            prompt.seek(0)
        with subprocess.Popen(argv, cwd=cwd, env=env,
                              stdin=prompt if input_text is not None else subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              **({"creationflags": subprocess.CREATE_NO_WINDOW} if windows
                                 else {"start_new_session": True})) as child:
            output = bytearray()
            # The first bytes survive truncation: agents announce their resumable session ID there.
            head = bytearray()
            if windows:
                pipe = wintypes.HANDLE(msvcrt.get_osfhandle(child.stdout.fileno()))
                peek = ctypes.windll.kernel32.PeekNamedPipe
            truncated = False

            def ready():
                """What can be read without waiting. A program left running may keep the pipe open for long."""
                if windows:
                    available = wintypes.DWORD()
                    if not peek(pipe, None, 0, None, ctypes.byref(available), None) or not available.value:
                        return b""
                    return child.stdout.read1(min(available.value, 4096))
                return os.read(child.stdout.fileno(), 4096) if select.select([child.stdout], [], [], 0)[0] else b""

            def drain():
                nonlocal truncated
                for _ in range(128):
                    if not (chunk := ready()):
                        break
                    if len(head) < 16384:
                        head.extend(chunk[:16384 - len(head)])
                    output.extend(chunk)
                    if len(output) > output_limit:
                        truncated = True
                        del output[:-output_limit]

            deadline = monotonic() + timeout
            failure = None
            while child.poll() is None:
                drain()
                if cancelled() or monotonic() >= deadline:
                    failure = "Process cancelled or timed out"
                    if windows:
                        taskkill = Path(os.environ["SystemRoot"]) / "System32" / "taskkill.exe"
                        try:
                            subprocess.run([taskkill, "/PID", str(child.pid), "/T", "/F"], capture_output=True,
                                           creationflags=subprocess.CREATE_NO_WINDOW, check=False, timeout=5)
                        except (OSError, subprocess.TimeoutExpired):
                            pass
                    else:
                        end_group(child)
                    if child.poll() is None:
                        child.kill()
                    break
                try:
                    child.wait(timeout=0.1)
                except subprocess.TimeoutExpired:
                    pass
            drain()
            result = {"exit_code": child.wait(), "output": output.decode("utf-8", errors="replace"),
                      "truncated": truncated, "head": head.decode("utf-8", errors="replace")}
            if failure:
                result["error"] = failure
            return result
