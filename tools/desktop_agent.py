"""Execute her workspace tools locally. Mutations and launches need user approval."""

import base64
from contextlib import nullcontext
import difflib
from fnmatch import fnmatch
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
from time import time
from uuid import uuid4

from approvals import ApprovalRequest, duration, file_target, windows_approval
from common import DEFAULT_CHARACTER, replace_file
from coding_delegates import CodingDelegates
from desktop_process import run_process, tool_path
from web_tools import WebTools
from screen_tools import ScreenTools, encode_png
from clipboard_tools import read_clipboard
from scheduled_tasks import ScheduledTasks, describe_schedule, next_run, normalize_schedule


TEXT_LIMIT = 1024 * 1024
OUTPUT_LIMIT = 12000
POINTING_REQUESTS = {"capture_pointing_screen", "zoom_pointing_screen", "show_screen_highlight"}
SCAN_LIMIT = 5000
SKIP_SCAN = {".git", ".venv", "venv", "node_modules", "__pycache__", "build", "dist"}
TOKEN = re.compile(
    r"(?:\bsk-(?:fish-)?[\w-]{16,}|\bgh[pousr]_[A-Za-z0-9_]{16,}|"
    r"\bgithub_pat_[A-Za-z0-9_]{16,}|\bAKIA[A-Z0-9]{16}\b)", re.ASCII)
WINDOWS = sys.platform == "win32"
# A local drive path such as C:\Users\me. UNC and device paths stay rejected.
ABSOLUTE = re.compile(r"[A-Za-z]:[\\/]" if WINDOWS else r"/")
# She asks for these by their Windows names too, whatever the computer.
APPS = ({"notepad": "notepad.exe", "calculator": "calc.exe", "file explorer": "explorer.exe"} if WINDOWS else
        {"textedit": "TextEdit", "calculator": "Calculator", "finder": "Finder",
         "notepad": "TextEdit", "file explorer": "Finder"})


class DesktopTools:
    def __init__(self, workspace, log, credentials=(), approval=windows_approval, auto_approve=None,
                 on_agent_finished=None, screen_allowed=None, clipboard_allowed=None, full_access=None,
                 background_allowed=None):
        self.workspace = Path(workspace).resolve(strict=True)
        if not self.workspace.is_dir():
            raise ValueError("The desktop-agent workspace must be a folder")
        self.log = log
        self.credentials = tuple(value for value in credentials if value)
        self.approval = approval
        self.auto_approve = auto_approve
        self.plan = []
        # Paths outside the workspace are off unless the user turns on "Let her use my whole computer".
        # Read on every call, so turning it off also fails an action still waiting for approval.
        self.full_access = full_access or (lambda: False)
        self.delegates = CodingDelegates(log.parent / "agent-runs", self.workspace, self.confined_path, self.redact,
                                         on_finished=on_agent_finished)
        self.handlers = {
            name: getattr(self, name) for name in (
                "list_files", "find_files", "search_files", "read_file", "edit_file", "create_file",
                "run_command", "open_path", "open_app", "update_plan")
        }
        self.handlers.update({
            "list_coding_agents": self.delegates.list_agents,
            "delegate_coding_task": self.delegates.delegate,
            "interrupt_coding_task": self.delegates.interrupt,
            "list_agent_runs": self.delegates.list_runs,
            "read_agent_report": self.delegates.read_report,
        })
        # Search keys live next to the other voice-chat keys (tavily.key or brave.key).
        self.web = WebTools(log.parent)
        self.handlers.update({"web_search": self.web.web_search, "fetch_url": self.web.fetch_url})
        # Screen access is off unless the user turns on "Let her see my screen".
        self.screen = ScreenTools(log.parent)
        self.screen_allowed = screen_allowed or (lambda: False)
        self.screen_file = log.parent / "screen-capture.png"
        self.pointing_file = log.parent / f"screen-pointing-{uuid4().hex}.png"
        self.pointing_capture = None
        self.cursor = None
        self.handlers.update({"screen_status": self.screen_status, "look_at_screen": self.look_at_screen})
        self.handlers.update({"capture_pointing_screen": self.capture_pointing_screen,
                              "zoom_pointing_screen": self.zoom_pointing_screen,
                              "show_screen_highlight": self.show_screen_highlight})
        # Clipboard access is off unless the user turns on "Let her read my clipboard".
        self.clipboard_allowed = clipboard_allowed or (lambda: False)
        self.clipboard_file = log.parent / "clipboard-image.png"
        self.handlers["read_clipboard"] = self.read_clipboard
        self.handlers["mcp_approval"] = self.mcp_approval
        # Recurring tasks she runs by herself and then reports on. voice_chat.py polls scheduler.due() while idle.
        self.scheduler = ScheduledTasks(log.parent / "scheduled-tasks.json")
        self.handlers.update({"schedule_task": self.schedule_task, "list_scheduled_tasks": self.list_scheduled_tasks,
                              "cancel_scheduled_task": self.cancel_scheduled_task,
                              "pause_scheduled_task": self.pause_scheduled_task})
        # Background input reads the enabled setting and app permissions on every call.
        self.background = None
        self.background_allowed = background_allowed or (lambda: False)
        self.background_apps_file = log.parent / "background-apps.txt"
        self.handlers.update({"background_windows": self.background_windows, "background_look": self.background_look,
                              "background_click": self.background_click, "background_type": self.background_type,
                              "background_key": self.background_key, "background_scroll": self.background_scroll})

    @staticmethod
    def task_summary(task):
        return {"id": task["id"], "name": task["name"], "when": describe_schedule(task["schedule"]),
                "enabled": task["enabled"], "next_run": task["next_run"], "last_run": task["last_run"],
                "can_act": task.get("actions", False)}

    def schedule_task(self, confirm, _cancel, prompt, name="", every_minutes=None, daily_at=None, days=None,
                      once_at=None, actions=False):
        schedule = {key: value for key, value in (("every_minutes", every_minutes), ("daily_at", daily_at),
                                                  ("days", days), ("once_at", once_at)) if value is not None}
        # Check everything first so the user is never asked to approve a task that would be refused.
        normalized = normalize_schedule(schedule)
        if next_run(normalized, self.scheduler.now()) is None:
            raise ValueError("That time has already passed")
        if not isinstance(prompt, str) or not prompt.strip():
            raise ValueError("Say what the task should do")
        wording = "\nIt may also change files and run commands (each still needs approval unless automatic mode is on)." \
            if actions is True else ""
        when = describe_schedule(normalized)
        if not confirm(ApprovalRequest(
                f"Let {DEFAULT_CHARACTER['name']} run this {when} while compAInion is open?{wording}\n\n{prompt.strip()[:600]}",
                title=f"Do this {when}?", allow="Schedule it",
                facts=[("Runs", "Only while compAInion is open")] +
                      ([("Access", "May also change files and run commands, asking each time unless approvals are automatic")] if actions is True else []),
                block=("text", prompt.strip()))):
            return {"error": "User declined this action", "approved": False}
        return {"task": self.task_summary(self.scheduler.add(name, prompt, normalized, actions)), "approved": True}

    def list_scheduled_tasks(self, _confirm, _cancel):
        return {"tasks": [self.task_summary(task) for task in self.scheduler.list()]}

    def cancel_scheduled_task(self, _confirm, _cancel, id):
        self.scheduler.remove(id)
        return {"cancelled": id}

    def pause_scheduled_task(self, _confirm, _cancel, id, paused=True):
        return {"task": self.task_summary(self.scheduler.set_enabled(id, paused is not True))}

    def background_input(self):
        if self.background is None:
            from background_input import BackgroundInput
            self.background = BackgroundInput(self.background_apps_file, self.agent_cursor(), self.background_allowed)
        return self.background

    def agent_cursor(self):
        if self.cursor is None:
            from agent_cursor import AgentCursor
            self.cursor = AgentCursor()
        return self.cursor

    def background_windows(self, _confirm, _cancel):
        background = self.background_input()
        apps = background.allowed_apps()
        if apps is not None and not apps:
            raise ValueError("No apps are allowed for background control. The user can add apps under "
                             "\"Let her use apps in the background\" or enable \"Allow every app\".")
        from screen_tools import window_text
        return {"all_apps_allowed": apps is None, "allowed_apps": sorted(apps or ()),
                "windows": [{"title": window_text(hwnd)[:200], "app": app}
                            for hwnd, app in background.permitted_windows(apps)]}

    def background_look(self, _confirm, _cancel, window):
        return self.background_input().list_controls(window)

    def background_click(self, confirm, _cancel, control, reason=""):
        background = self.background_input()
        name = self.control_name(background, control)
        if not confirm(ApprovalRequest(
                f"Let {DEFAULT_CHARACTER['name']} click \"{name}\" in the background?\n{str(reason)[:300]}",
                title="Click this for you?", allow="Click it",
                facts=[("Button", name)] + ([("Why", str(reason)[:300])] if str(reason).strip() else []))):
            return {"error": "User declined this action", "approved": False}
        return {**background.click(control), "approved": True}

    def background_type(self, confirm, _cancel, control, text, replace=True, submit=False):
        background = self.background_input()
        name = self.control_name(background, control)
        if not isinstance(text, str):
            raise ValueError("Text must be a string")
        ending = "\nThen she presses Enter." if submit is True else ""
        if not confirm(ApprovalRequest(
                f"Let {DEFAULT_CHARACTER['name']} type into \"{name}\" in the background?{ending}\n\n{text[:600]}",
                title="Type this for you?", allow="Type it",
                facts=[("Into", name)] + ([("Then", "Presses Enter")] if submit is True else []), block=("text", text))):
            return {"error": "User declined this action", "approved": False}
        return {**background.type_text(control, text, replace is not False, submit is True), "approved": True}

    def background_key(self, confirm, _cancel, window, key):
        background = self.background_input()
        # A Mac app takes a key without coming forward.
        note = [("Note", "The window comes forward for a split second")] if WINDOWS else []
        if not confirm(ApprovalRequest(
                f"Let {DEFAULT_CHARACTER['name']} press \"{key}\" in \"{window}\"?" + (
                    "\nThe window comes forward for a split second so the app accepts the key, then your window gets "
                    "focus back." if WINDOWS else ""),
                title="Press this key for you?", allow="Press it",
                facts=[("Key", key), ("Window", window), *note])):
            return {"error": "User declined this action", "approved": False}
        return {**background.press_key(window, key), "approved": True}

    def background_scroll(self, confirm, _cancel, control, amount):
        background = self.background_input()
        name = self.control_name(background, control)
        if not confirm(ApprovalRequest(
                f"Let {DEFAULT_CHARACTER['name']} scroll \"{name}\" by {amount} in the background?",
                title="Scroll this for you?", allow="Scroll it", facts=[("In", name), ("By", amount)])):
            return {"error": "User declined this action", "approved": False}
        return {**background.scroll(control, amount), "approved": True}

    @staticmethod
    def control_name(background, control):
        element, _ = background.element(control)
        return (element.CurrentName or "control")[:120]

    def mcp_approval(self, confirm, _cancel, summary="", prompt=None):
        # Asks before an MCP server call or a change to her MCP config. Always shows the prompt, even when
        # approvals are automatic: each server has its own Ask first / Automatic choice, checked by the caller.
        if not isinstance(summary, str) or not summary.strip():
            raise ValueError("Missing approval summary")
        summary = self.redact(summary.strip())[:1500]
        if prompt is not None:  # The same question for the app's prompt, from tools/mcp_client.mjs.
            def clean(value):
                return self.redact(value) if isinstance(value, str) else [clean(part) for part in value]
            summary = ApprovalRequest(summary, **{name: clean(value) for name, value in prompt.items()})
        return {"approved": bool(confirm(summary, always_ask=True))}

    def redact(self, text):
        for value in self.credentials:
            text = text.replace(value, "[redacted]")
        return TOKEN.sub("[redacted]", text)

    def safe_result(self, value):
        if isinstance(value, str):
            return self.redact(value)
        if isinstance(value, list):
            return [self.safe_result(item) for item in value]
        if isinstance(value, dict):
            return {key: self.safe_result(item) for key, item in value.items()}
        return value

    def path(self, name="."):
        """Resolve a tool path. Absolute local paths are accepted only while full disk access is on."""
        if not isinstance(name, str) or len(name) > 1024:
            raise ValueError("Supply a workspace-relative path")
        if ABSOLUTE.match(name) and (not WINDOWS or ":" not in name[2:]):
            if not self.full_access():
                raise ValueError("Full disk access is off. The user can turn on \"Let her use my whole "
                                 "computer\" in settings. Otherwise supply a workspace-relative path.")
            relative = Path(name)
            parts = relative.parts[1:]
        else:
            relative = Path(name)
            if relative.anchor or WINDOWS and (":" in name or relative.is_reserved()):
                raise ValueError("Supply a workspace-relative path")
            parts = relative.parts
        if "\x00" in name or WINDOWS and any(part != ".." and (part.endswith((".", " ")) or Path(part).is_reserved())
                                             for part in parts):
            raise ValueError("Invalid workspace path")
        target = (self.workspace / relative).resolve()
        if target.is_relative_to(self.workspace):
            inside = target.relative_to(self.workspace).parts
        elif not relative.is_absolute():
            raise ValueError("Path is outside the workspace")
        else:
            # Absolute path outside the workspace (full disk access is on).
            # Deny check goes here later: raise ValueError for blocked locations.
            inside = target.parts[1:]
        if any(self.private(part) for part in inside):
            raise ValueError("Credential files and repository internals are excluded")
        return target

    def confined_path(self, name="."):
        """Workspace-only resolver for coding delegates, whatever the full disk access setting."""
        target = self.path(name)
        if not target.is_relative_to(self.workspace):
            raise ValueError("Coding agents must stay inside the workspace")
        return target

    def display(self, target):
        """Workspace-relative name for workspace files, the full path for anything else."""
        if target.is_relative_to(self.workspace):
            return target.relative_to(self.workspace).as_posix()
        return str(target)

    @staticmethod
    def private(name):
        name = name.lower()
        return (name in {".git", ".npmrc", ".netrc", ".pypirc", "credentials", "secrets"}
                or name.startswith("screen-pointing-") and name.endswith(".png")
                or name == ".env" or name.startswith(".env.")
                or name.endswith((".key", ".pem", ".pfx", ".p12"))
                or name.startswith(("id_ed25519", "id_rsa")))

    @staticmethod
    def link(path):
        if path.is_symlink():
            return True
        attributes = getattr(path.lstat(), "st_file_attributes", 0)
        return bool(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)

    def files(self, path):
        for folder, subdirs, filenames in os.walk(path):
            directory = Path(folder)
            subdirs[:] = sorted(name for name in subdirs
                                if name.lower() not in SKIP_SCAN and not self.private(name)
                                and not self.link(directory / name))
            for name in sorted(filenames):
                source = directory / name
                if not self.private(name) and not self.link(source):
                    yield source

    @staticmethod
    def read_text(path):
        if not path.is_file():
            raise ValueError("Path must point to a regular file")
        with path.open("rb") as handle:
            raw = handle.read(TEXT_LIMIT + 1)
        if len(raw) > TEXT_LIMIT or b"\x00" in raw:
            raise ValueError("Use a UTF-8 text file of at most 1 MiB")
        return raw.decode("utf-8")

    def execute(self, name, args, status, cancelled, *, allow_pointing=False):
        approval_mode = None
        try:
            if name not in self.handlers or not isinstance(args, dict):
                raise ValueError("Unknown tool or invalid arguments")
            if name in POINTING_REQUESTS and not allow_pointing:
                raise ValueError("Screen pointing requires an interactive desktop turn")
            if cancelled():
                return {"error": "Session closed"}
            status(f"Working: {name.replace('_', ' ')}")

            def confirm(summary, always_ask=False):
                nonlocal approval_mode
                if cancelled():
                    return False
                if not always_ask and self.auto_approve and self.auto_approve():
                    approval_mode = "automatic"
                    return True
                approval_mode = "ask"
                status("Waiting for approval")
                allowed = self.approval(summary, cancelled)
                status(f"Working: {name.replace('_', ' ')}")
                return allowed

            result = self.handlers[name](confirm, cancelled, **args)
        except (OSError, TypeError, ValueError) as error:
            result = {"error": str(error)}
        with self.log.open("a", encoding="utf-8") as handle:
            handle.write(json.dumps({"time": time(), "tool": name, "ok": "error" not in result,
                                     "approved": result.get("approved"), "approval_mode": approval_mode}) + "\n")
        return self.safe_result(result)

    def list_files(self, _confirm, _cancel, path="."):
        directory = self.path(path)
        entries = sorted(directory.iterdir(), key=lambda entry: entry.name.casefold())
        public = [entry for entry in entries if not self.private(entry.name) and not self.link(entry)]
        return {"entries": [entry.name + ("/" if entry.is_dir() else "") for entry in public[:200]],
                "truncated": len(public) > 200}

    def find_files(self, _confirm, cancel, pattern):
        if not isinstance(pattern, str) or not pattern or len(pattern) > 300:
            raise ValueError("Supply a glob pattern up to 300 characters")
        matches = []
        for index, path in enumerate(self.files(self.workspace)):
            if index == SCAN_LIMIT or len(matches) == 200 or cancel():
                return {"files": matches, "truncated": True}
            name = path.relative_to(self.workspace).as_posix()
            if fnmatch(name, pattern) or (pattern.startswith("**/") and fnmatch(name, pattern[3:])):
                matches.append(name)
        return {"files": matches}

    def search_files(self, _confirm, cancel, query, path="."):
        if not isinstance(query, str) or not query.strip() or len(query) > 300:
            raise ValueError("Supply a literal search phrase up to 300 characters")
        target = self.path(path)
        matches = []
        needle = query.lower()
        for index, file in enumerate(self.files(target) if target.is_dir() else [target]):
            if index == SCAN_LIMIT or cancel():
                return {"matches": matches, "truncated": True}
            try:
                lines = self.read_text(file).splitlines()
            except (OSError, ValueError):
                continue
            for number, line in enumerate(lines, 1):
                offset = line.lower().find(needle)
                if offset >= 0:
                    matches.append({"path": self.display(file), "line": number,
                                    "text": self.redact(line)[max(0, offset - 120):max(0, offset - 120) + 300]})
                    if len(matches) == 40:
                        return {"matches": matches, "truncated": True}
        return {"matches": matches}

    def read_file(self, _confirm, _cancel, path, start=1, lines=120):
        if type(start) is not int or type(lines) is not int or start < 1 or not 1 <= lines <= 300:
            raise ValueError("Use a positive start line and request up to 300 lines")
        original = self.read_text(self.path(path)).splitlines()
        result = []
        characters = 0
        for number, original_line in enumerate(original[start - 1:start - 1 + lines], start):
            line = self.redact(original_line)
            if characters + len(line) > OUTPUT_LIMIT:
                if not result:
                    return {"text": f"{number}: {line[:OUTPUT_LIMIT]}", "truncated_line": True, "total_lines": len(original)}
                break
            characters += len(line)
            result.append(f"{number}: {line}")
        next_line = start + len(result)
        return {"text": "\n".join(result), "total_lines": len(original),
                "next_line": next_line if next_line <= len(original) else None}

    def file_change(self, path, original, replacement, confirm):
        if "\x00" in replacement:
            raise ValueError("File edits must contain valid text")
        if len(replacement.encode("utf-8")) > TEXT_LIMIT:
            raise ValueError("The edited file would exceed 1 MiB")
        before = original.splitlines(keepends=True) if original is not None else []
        # A last line without a line break would run into the next one.
        diff = "".join(line if line.endswith("\n") else line + "\n" for line in difflib.unified_diff(
            before, replacement.splitlines(keepends=True), fromfile="Current", tofile="Proposed"))
        if len(diff) > 10000:
            raise ValueError("Make this change in smaller edits so the approval can show the complete diff")
        if not confirm(ApprovalRequest(
                f"Apply this change?\n{path}\n\n{diff}", target=file_target(path),
                title="Create this file?" if original is None else "Change this file?",
                allow="Create file" if original is None else "Change file",
                # Without the two lines that name the files.
                block=("diff", diff.partition("@@")[1] + diff.partition("@@")[2].rstrip("\r\n")) if diff else None)):
            return {"error": "User declined this change", "approved": False}
        # Recheck after approval so a long-running dialog cannot overwrite a user's edit.
        if self.path(self.display(path)) != path or (
                (path.exists() if original is None else self.read_text(path) != original)):
            raise ValueError("The file changed while approval was pending")
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".waifu-", delete=False) as handle:
            temporary = Path(handle.name)
            try:
                handle.write(replacement.encode("utf-8"))
                handle.close()
                if original is None:
                    os.link(temporary, path)
                else:
                    os.chmod(temporary, stat.S_IMODE(path.stat().st_mode))
                    temporary.replace(path)
            finally:
                temporary.unlink(missing_ok=True)
        return {"path": self.display(path), "approved": True}

    def create_file(self, confirm, _cancel, path, content):
        target = self.path(path)
        if target.exists():
            raise ValueError("File already exists. Use edit_file to change it.")
        if not target.parent.is_dir():
            raise ValueError("The parent directory must exist")
        if not isinstance(content, str):
            raise ValueError("File content must be text")
        return self.file_change(target, None, content, confirm)

    def edit_file(self, confirm, _cancel, path, old_text, new_text):
        target = self.path(path)
        original = self.read_text(target)
        if not isinstance(old_text, str) or not isinstance(new_text, str) or not old_text or old_text == new_text:
            raise ValueError("Supply nonempty old_text and a different replacement")
        if "\r\n" in original and "\r\n" not in old_text:
            old_text = old_text.replace("\n", "\r\n")
            new_text = new_text.replace("\r\n", "\n").replace("\n", "\r\n")
        if original.count(old_text) != 1:
            raise ValueError("old_text must match exactly one location")
        return self.file_change(target, original, original.replace(old_text, new_text, 1), confirm)

    def run_command(self, confirm, cancel, command, cwd=".", timeout_seconds=60):
        if not isinstance(command, str) or not command.strip() or len(command) > 3000 or "\x00" in command:
            raise ValueError(f"Supply a {'PowerShell' if WINDOWS else 'zsh'} command up to 3,000 characters")
        if type(timeout_seconds) is not int or not 1 <= timeout_seconds <= 300:
            raise ValueError("Timeout must be between 1 and 300 seconds")
        directory = self.path(cwd)
        if not directory.is_dir():
            raise ValueError("Command working directory must be a folder")
        if not confirm(ApprovalRequest(
                f"Run this {'PowerShell command with your Windows permissions' if WINDOWS else 'command with your permissions on this Mac'}?\n"
                f"Folder: {directory}\nTimeout: {timeout_seconds} seconds\n\n{command}",
                title="Run this command?", allow="Run command",
                facts=[("Folder", directory), ("Stops after", duration(timeout_seconds))], block=("code", command),
                caution=f"It can do anything your {'Windows' if WINDOWS else 'Mac'} account can.")):
            return {"error": "User declined this command", "approved": False}
        if self.path(cwd) != directory:
            raise ValueError("Command folder changed while approval was pending")
        env = {key: value for key, value in os.environ.items()
               if not any(word in key.upper() for word in ("TOKEN", "PASSWORD", "SECRET", "API_KEY", "APIKEY"))
               and not any(secret in value for secret in self.credentials)}
        if not WINDOWS:
            env["PATH"] = tool_path(env.get("PATH", ""))
            # -f leaves out the user's own startup files, as -NoProfile does for PowerShell.
            return {**run_process(["/bin/zsh", "-f", "-c", command], directory, env, timeout_seconds, cancel,
                                  output_limit=OUTPUT_LIMIT), "approved": True}
        windows = Path(os.environ["SystemRoot"]) / "System32"
        shell = windows / "WindowsPowerShell" / "v1.0" / "powershell.exe"
        body = base64.b64encode(command.encode("utf-8")).decode("ascii")
        script = f"""
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$ProgressPreference = 'SilentlyContinue'
$ErrorActionPreference = 'Stop'
try {{
    & ([scriptblock]::Create([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('{body}'))))
    $ok = $?
    if ($null -ne $LASTEXITCODE) {{ exit $LASTEXITCODE }}
    if (-not $ok) {{ exit 1 }}
}} catch {{
    [Console]::Error.WriteLine($_.ToString())
    exit 1
}}
"""
        encoded = base64.b64encode(script.encode("utf-16le")).decode("ascii")
        return {**run_process([shell, "-NoLogo", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
                              directory, env, timeout_seconds, cancel, output_limit=OUTPUT_LIMIT), "approved": True}

    def open_path(self, confirm, _cancel, path):
        target = self.path(path)
        if not target.exists():
            raise ValueError("Path does not exist")
        if not confirm(ApprovalRequest(
                f"Open this item{' in Windows' if WINDOWS else ''}?\n\n{target}", target=file_target(target),
                title="Open this folder?" if target.is_dir() else "Open this file?",
                allow="Open folder" if target.is_dir() else "Open file")):
            return {"error": "User declined opening the item", "approved": False}
        if self.path(path) != target:
            raise ValueError("The item moved while approval was pending")
        self.launch(target)
        return {"opened": str(target), "approved": True}

    @staticmethod
    def launch(*target):
        """Open a file, a folder or, with -a, an app, as a double-click would."""
        if WINDOWS:
            os.startfile(*target)
            return
        opened = subprocess.run(["/usr/bin/open", *map(str, target)], stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, timeout=20, check=False)
        if opened.returncode:
            raise ValueError(opened.stderr.strip()[:300] or "macOS could not open that")

    def open_app(self, confirm, _cancel, app):
        if not isinstance(app, str) or app.lower() not in APPS:
            raise ValueError("Choose Notepad, Calculator, or File Explorer" if WINDOWS
                             else "Choose TextEdit, Calculator, or Finder")
        if not WINDOWS:
            app = APPS[app.lower()]
        if not confirm(ApprovalRequest(f"Open {app} on this computer?", title=f"Open {app.title()}?", allow="Open app")):
            return {"error": "User declined opening the app", "approved": False}
        if WINDOWS:
            windows = Path(os.environ["SystemRoot"])
            self.launch(windows / APPS[app.lower()] if app.lower() == "file explorer"
                        else windows / "System32" / APPS[app.lower()])
        else:
            self.launch("-a", app)
        return {"opened": app, "approved": True}

    def screen_status(self, confirm, cancel):
        if not self.screen_allowed():
            raise ValueError("Screen access is off. The user can turn on \"Let her see my screen\" in settings.")
        return self.screen.screen_status(confirm, cancel)

    def read_clipboard(self, _confirm, _cancel, question=None):
        """Text and files come back directly. An image is saved for the chat side to describe, then deleted."""
        if not self.clipboard_allowed():
            raise ValueError("Clipboard access is off. The user can turn on \"Let her read my clipboard\" in settings.")
        content = read_clipboard()
        png = content.pop("png", None)
        if png is not None:
            replace_file(self.clipboard_file, png)
            content["image_file"] = str(self.clipboard_file)
        return content

    def look_at_screen(self, _confirm, _cancel, window=None, question=None):
        """Capture the screen (or one window) for the chat side's vision step. It reads and deletes the file."""
        if not self.screen_allowed():
            raise ValueError("Screen access is off. The user can turn on \"Let her see my screen\" in settings.")
        if window is not None and (not isinstance(window, str) or len(window) > 200):
            raise ValueError("Name the window by part of its title or app name")
        if self.cursor and not window and not self.cursor.excluded_from_capture:
            self.cursor.hide()
        png, details = self.screen.screenshot(window.strip() if window and window.strip() else None)
        replace_file(self.screen_file, png)
        return {**details, "image_file": str(self.screen_file)}

    def clear_pointing_capture(self):
        self.pointing_capture = None
        self.pointing_file.unlink(missing_ok=True)

    def capture_pointing_screen(self, _confirm, _cancel, window=None):
        self.clear_pointing_capture()
        if not self.screen_allowed():
            raise ValueError('Turn on "Let her see my screen" to highlight something')
        if window is not None and (not isinstance(window, str) or len(window) > 200):
            raise ValueError("Name the window by part of its title or app name")
        if self.cursor:
            self.cursor.hide()
        frame, target = self.screen.pointing_frame(window.strip() if window else None)
        capture_id = uuid4().hex
        self.pointing_file.write_bytes(encode_png(frame.rgb))
        self.pointing_capture = (capture_id, frame)
        height, width = frame.rgb.shape[:2]
        return {"capture_id": capture_id, "image_file": str(self.pointing_file),
                "size": [width, height], "window": target}

    def pointing_frame(self, capture_id):
        pending = self.pointing_capture
        if pending is None or pending[0] != capture_id:
            raise ValueError("The screenshot for this highlight is no longer current")
        return pending[1]

    def zoom_pointing_screen(self, _confirm, _cancel, capture_id, box):
        """Enlarge the screenshot around a first guess, so the vision step can place it exactly."""
        frame = self.pointing_frame(capture_id)
        if not self.screen_allowed():
            raise ValueError("Screen access was turned off")
        rgb, left, top, scale = frame.zoom(box)
        self.pointing_file.write_bytes(encode_png(rgb))
        height, width = rgb.shape[:2]
        return {"image_file": str(self.pointing_file), "size": [width, height],
                "left": left, "top": top, "scale": scale}

    def show_screen_highlight(self, _confirm, cancel, capture_id, box):
        frame = self.pointing_frame(capture_id)
        self.clear_pointing_capture()
        if not self.screen_allowed():
            raise ValueError("Screen access was turned off")
        desktop_box = frame.desktop_box(box)
        # Check Studio against the visible desktop with its contents still present.
        capture_scope = self.screen.without_her() if frame.monitor is not None else nullcontext()
        with capture_scope:
            if not frame.unchanged(box, desktop_box):
                if frame.monitor is None:
                    raise ValueError("Bring Studio to the front and ask me to look again.")
                raise ValueError("The screen changed before I could point. Ask me to look again.")
        if cancel() or not self.screen_allowed():
            raise ValueError("The screen pointing request was cancelled")
        if not self.agent_cursor().highlight(desktop_box):
            return {"error": "I couldn't display the highlight.", "reason": "overlay_unavailable"}
        return {"shown": True}

    def update_plan(self, _confirm, _cancel, steps):
        if not isinstance(steps, list) or len(steps) > 12:
            raise ValueError("Provide up to twelve plan items")
        for step in steps:
            if (not isinstance(step, dict) or not isinstance(step.get("task"), str)
                    or not step["task"].strip() or len(step["task"]) > 180
                    or step.get("state") not in ("pending", "in_progress", "done")):
                raise ValueError("Each plan item needs a short task and valid state")
        self.plan = [{"task": step["task"], "state": step["state"]} for step in steps]
        return {"plan": self.plan}
