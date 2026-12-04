"""Bounded Windows subprocess capture shared by the shell and agent tools."""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import subprocess
import tempfile
from time import monotonic


def run_process(argv, cwd, env, timeout, cancelled, *, output_limit=12000, input_text=None):
    import msvcrt

    with tempfile.TemporaryFile() as prompt:
        if input_text is not None:
            prompt.write(input_text.encode("utf-8"))
            prompt.seek(0)
        with subprocess.Popen(argv, cwd=cwd, env=env,
                              stdin=prompt if input_text is not None else subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW) as child:
            output = bytearray()
            # The first bytes survive truncation: agents announce their resumable session ID there.
            head = bytearray()
            pipe = wintypes.HANDLE(msvcrt.get_osfhandle(child.stdout.fileno()))
            peek = ctypes.windll.kernel32.PeekNamedPipe
            truncated = False

            def drain():
                nonlocal truncated
                for _ in range(128):
                    available = wintypes.DWORD()
                    if not peek(pipe, None, 0, None, ctypes.byref(available), None) or not available.value:
                        break
                    chunk = child.stdout.read1(min(available.value, 4096))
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
                    taskkill = Path(os.environ["SystemRoot"]) / "System32" / "taskkill.exe"
                    try:
                        subprocess.run([taskkill, "/PID", str(child.pid), "/T", "/F"], capture_output=True,
                                       creationflags=subprocess.CREATE_NO_WINDOW, check=False, timeout=5)
                    except (OSError, subprocess.TimeoutExpired):
                        pass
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
