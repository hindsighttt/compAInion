"""Run installed coding CLIs and retain their reports and resumable session IDs."""

import json
import os
from pathlib import Path
import re
import shutil
import tempfile
from threading import Lock, Thread
from datetime import datetime, timezone
from uuid import uuid4

from desktop_process import run_process


AGENTS = {"claude": "Claude Code", "codex": "Codex", "opencode": "OpenCode"}
ID = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_-]{0,127}\Z")
MODEL = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9._/#:-]{0,119}\Z")
REPORT_LIMIT = 200_000
AGENT_OUTPUT_LIMIT = 2 * 1024 * 1024
PENDING_NOTE = ("Finished. Its report is being delivered to you as a background notification. "
                "Do not describe its results until that notification arrives.")


def command_prefix(agent):
    native = shutil.which(agent + ".exe")
    if agent == "claude" and native:
        return [native]
    # Launch npm entry points directly. Passing model prompts through a .cmd
    # shim would give cmd.exe a chance to interpret their metacharacters.
    shim = shutil.which(agent + ".cmd")
    packages = {
        "claude": "@anthropic-ai/claude-code/cli.js",
        "codex": "@openai/codex/bin/codex.js",
        "opencode": "@opencode/cli/bin/opencode.exe",
    }
    if shim:
        modules = Path(shim).parent / "node_modules"
        entry = modules / packages[agent]
        if entry.is_file():
            if entry.suffix == ".exe":
                return [str(entry)]
            node = shutil.which("node.exe")
            if node:
                return [node, str(entry)]
        if agent == "opencode":
            entry = modules / "opencode-ai/bin/opencode"
            node = shutil.which("node.exe")
            if node and entry.is_file():
                return [node, str(entry)]
    return [native] if native else None


def opencode_config(access, major):
    if major >= 2:
        rule = lambda action, effect: {"action": action, "resource": "*", "effect": effect}
        rules = [rule("*", "deny"), *(rule(action, "allow") for action in ("read", "glob", "grep"))]
        if access == "work":
            rules.extend(rule(action, "allow") for action in ("edit", "shell"))
        return {"share": "disabled", "automations": False, "update": "disable",
                "agents": {"waifu-delegate": {"mode": "primary", "permissions": rules}}}
    permissions = {"*": "deny", "read": "allow", "glob": "allow", "grep": "allow",
                   "external_directory": "deny"}
    if access == "work":
        permissions.update(edit="allow", bash="allow")
    return {"share": "disabled", "autoupdate": False,
            "agent": {"waifu-delegate": {"mode": "primary", "permission": permissions}}}


def invocation(agent, access, session, model, prompt, opencode_major=2):
    options = []
    if agent == "claude":
        allowed = "Read,Glob,Grep" if access == "review" else "Read,Glob,Grep,Edit,Write,Bash,PowerShell"
        mode = "plan" if access == "review" else "acceptEdits"
        options = ["-p", "--restricted", "--permission-mode", mode, "--permission-prompts", "none",
                   "--output-format", "json", "--tools", allowed]
        if access == "work":
            options.extend(["--allowedTools", "Read,Glob,Grep,Edit,Write,Bash,PowerShell"])
        if session:
            options.extend(["--resume", session])
        if model:
            options.extend(["--model", model])
        return [*options, "--", prompt], None
    if agent == "codex":
        sandbox = "read-only" if access == "review" else "workspace-write"
        options = ["-a", "never", "-s", sandbox, "-c", "features.prefer_mxc=true",
                   "exec", "--json", "--skip-git-repo-check"]
        if model:
            options.extend(["--model", model])
        if session:
            options.extend(["resume", session])
        return [*options, "-"], prompt
    options = ["--standalone"] if opencode_major >= 2 else []
    options.extend(["run", "--format", "json", "--agent", "waifu-delegate"])
    if session:
        options.extend(["--session", session])
    if model:
        options.extend(["--model", model])
    return [*options, "--", prompt], None


def summarize_output(agent, output):
    report = []
    errors = []
    session = None
    for line in output.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict):
            continue
        kind = event.get("type")
        if agent == "codex":
            if kind == "thread.started":
                session = event.get("thread_id")
            if kind == "item.completed":
                item = event.get("item") or {}
                if item.get("type") == "agent_message" and isinstance(item.get("text"), str):
                    report[:] = [item["text"]]
            if kind == "turn.failed" or kind == "error":
                error = event.get("error") or event.get("message")
                if isinstance(error, dict):
                    error = error.get("message") or error.get("data")
                if error:
                    errors.append(str(error))
        elif agent == "claude" and kind == "result":
            session = event.get("session_id")
            if isinstance(event.get("result"), str):
                report[:] = [event["result"]]
            if event.get("is_error"):
                errors.append(str(event.get("errors") or event.get("result") or "Claude Code reported an error"))
        elif agent == "opencode":
            session = event.get("sessionID") or event.get("sessionId") or session
            part = event.get("part") or {}
            if kind == "text" and isinstance(part.get("text"), str):
                report.append(part["text"])
            if kind == "error":
                error = event.get("error")
                if isinstance(error, dict):
                    error = (error.get("data") or {}).get("message") or error.get("message") or error
                errors.append(str(error or "OpenCode reported an error"))
    if not isinstance(session, str) or not ID.fullmatch(session):
        session = None
    return "\n\n".join(report).strip(), session, "\n".join(errors)


class CodingDelegates:
    def __init__(self, directory, workspace, resolve, redact, on_finished=None):
        self.directory = directory
        self.workspace = workspace
        self.resolve = resolve
        self.redact = redact
        # Called from a worker thread with the finished run's report. Keep it thread-safe.
        self.on_finished = on_finished
        self.lock = Lock()
        self.running = {}
        # A finished run stays here, keyed by run ID, from the moment its process exits until the
        # consumer claims its notification. Until then its report is withheld from the read and list
        # tools, so the assistant cannot announce results ahead of (and again with) the notification.
        self.undelivered = {}
        # Run IDs whose notification has been claimed for the conversation in this session.
        self.delivered = set()

    def active(self):
        # Counts runs whose notification is still owed so callers keep waiting until it is delivered.
        with self.lock:
            return len(self.running) + len(self.undelivered)

    def claim_delivery(self, run_id):
        """Mark a finished run's notification as delivered. True only for the first claim of that run."""
        with self.lock:
            if run_id in self.delivered or self.undelivered.pop(run_id, None) is None:
                return False
            self.delivered.add(run_id)
            return True

    def list_agents(self, _confirm, _cancel):
        return {"agents": [{"agent": key, "name": name, "installed": command_prefix(key) is not None}
                           for key, name in AGENTS.items()]}

    def record(self, run_id):
        if not isinstance(run_id, str) or not re.fullmatch(r"[a-f0-9]{32}", run_id):
            raise ValueError("Choose a run ID returned by list_agent_runs")
        with self.lock:
            if run_id in self.running:
                raise ValueError("That agent run is still in progress. Its report arrives when it finishes.")
            if run_id in self.undelivered:
                raise ValueError("That agent run just finished. Its report is arriving as a background "
                                 "notification; wait for it.")
        path = self.directory / (run_id + ".json")
        if path.is_symlink() or not path.is_file():
            raise ValueError("Agent run was not found")
        if path.stat().st_size > REPORT_LIMIT * 8:
            raise ValueError("Agent report exceeds the supported size")
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("workspace") != str(self.workspace):
            raise ValueError("Agent run belongs to a different workspace")
        return data

    def list_runs(self, _confirm, _cancel, agent=None):
        if agent is not None and agent not in AGENTS:
            raise ValueError("Choose claude, codex, or opencode")
        with self.lock:
            runs = [dict(info, status="running") for info in self.running.values()
                    if agent is None or agent == info["agent"]]
            runs.extend(dict(info, status="finishing", note=PENDING_NOTE) for info in self.undelivered.values()
                        if agent is None or agent == info["agent"])
        if not self.directory.is_dir():
            return {"runs": runs}
        paths = sorted(self.directory.glob("*.json"), key=lambda path: path.stat().st_mtime, reverse=True)
        for path in paths[:500]:
            try:
                record = self.record(path.stem)
            except (ValueError, OSError):
                continue
            if agent is None or agent == record["agent"]:
                runs.append({key: record.get(key) for key in
                             ("run_id", "agent", "access", "cwd", "completed", "ok", "resumable")}
                            | {"status": "finished"})
                if len(runs) == 15:
                    break
        return {"runs": runs}

    def read_report(self, _confirm, _cancel, run_id, offset=0):
        if type(offset) is not int or offset < 0:
            raise ValueError("Report offset must be a nonnegative integer")
        with self.lock:
            if run_id in self.running:
                return {**self.running[run_id], "status": "running",
                        "note": "Still working. Its results are unknown until the report is delivered as a "
                                "background notification. Do not guess or check again."}
            if run_id in self.undelivered:
                return {**self.undelivered[run_id], "status": "finishing", "note": PENDING_NOTE}
            delivered = run_id in self.delivered
        record = self.record(run_id)
        contents = record["report"]
        chunk = contents[offset:offset + 12000]
        end = offset + len(chunk)
        answer = {**{key: record.get(key) for key in
                     ("run_id", "agent", "ok", "error", "exit_code", "resumable", "report_truncated")},
                  "report": chunk, "next_offset": end if end < len(contents) else None}
        if delivered:
            answer["already_delivered"] = True
            answer["note"] = ("This report was already delivered to the conversation. Use it only to answer "
                              "the user's follow-up; do not announce or summarize the run again.")
        return answer

    def delegate(self, confirm, cancel, agent, task, access=None, cwd=None, resume_run_id=None,
                 model=None, timeout_seconds=480):
        if not isinstance(agent, str) or agent not in AGENTS:
            raise ValueError("Choose claude, codex, or opencode")
        if not isinstance(task, str) or not task.strip() or len(task) > 8000 or "\x00" in task:
            raise ValueError("Supply a task up to 8,000 characters")
        if type(timeout_seconds) is not int or not 1 <= timeout_seconds <= 1800:
            raise ValueError("Timeout must be between 1 and 1,800 seconds")
        if model is not None and (not isinstance(model, str) or not MODEL.fullmatch(model)):
            raise ValueError("Invalid model identifier")
        prefix = command_prefix(agent)
        if not prefix:
            raise ValueError(f"{AGENTS[agent]} is unavailable. Install its CLI and put it on PATH.")
        session = None
        if resume_run_id is not None:
            previous = self.record(resume_run_id)
            if previous.get("agent") != agent or not previous.get("resumable"):
                raise ValueError("That run cannot be resumed by this agent")
            if (access is not None and access != previous["access"]) or (cwd is not None and cwd != previous["cwd"]):
                raise ValueError("Resume in the original folder and access mode, or start a new run")
            session = previous.get("session")
            if not isinstance(session, str) or not ID.fullmatch(session):
                raise ValueError("The saved agent session ID is invalid")
            access, cwd = previous["access"], previous["cwd"]
            if model is None:
                model = previous.get("model")
        access = "review" if access is None else access
        if access not in ("review", "work"):
            raise ValueError("Choose review or work access")
        directory = self.resolve("." if cwd is None else cwd)
        if not directory.is_dir():
            raise ValueError("Agent working directory must be a folder")
        relative = directory.relative_to(self.workspace).as_posix()
        description = ("Inspect and report using the CLI's review permissions" if access == "review" else
                       "Allow the CLI to edit files and run commands as permitted by its settings")
        model_text = f"Model: {model}\n" if model else ""
        if not confirm(f"Send this task to {AGENTS[agent]}?\n\nFolder: {directory}\n"
                       f"{description}\n{model_text}Timeout: {timeout_seconds} seconds\n\n{task}"):
            return {"error": "User declined this delegation", "approved": False}
        if self.resolve(relative) != directory:
            raise ValueError("Agent working directory changed while approval was pending")
        self.directory.mkdir(parents=True, exist_ok=True)
        prompt = (task + "\n\nUse the current workspace. Return a report covering results, files changed, "
                  "checks actually run, and any blockers. Do not publish, deploy, or contact third parties "
                  "as part of this task unless the user separately authorizes it.")
        if access == "review":
            prompt += "\nReview only. Do not edit files or run commands that make changes."
        env = {key: value for key, value in os.environ.items()
               if key.upper() not in {"DEEPSEEK_API_KEY", "FISH_API_KEY", "TAVILY_API_KEY", "BRAVE_SEARCH_API_KEY", "CLAUDECODE",
                                      "CODEX_APP_TOOLS_PIPE_PATH", "CODEX_THREAD_ID",
                                      "CODEX_TOOL_CALL_ID", "CODEX_SESSION_ID"}}
        run_id = uuid4().hex
        info = {"run_id": run_id, "agent": agent, "access": access, "cwd": relative,
                "started": datetime.now(timezone.utc).isoformat()}
        with self.lock:
            self.running[run_id] = info
        job = dict(run_id=run_id, agent=agent, access=access, relative=relative, directory=directory,
                   prefix=prefix, session=session, model=model, prompt=prompt, env=env,
                   timeout_seconds=timeout_seconds, cancel=cancel, resume_run_id=resume_run_id)
        Thread(target=self.background, kwargs=job, name=f"agent-{agent}-{run_id[:8]}", daemon=True).start()
        return {"approved": True, "status": "running", "run_id": run_id, "agent": agent,
                "note": f"{AGENTS[agent]} is working in the background. Tell the user it was launched and "
                        "end your turn. Do not wait, poll, or guess at its results; its report is delivered "
                        "automatically as a background notification when it finishes."}

    def background(self, run_id, resume_run_id, **job):
        answer = None
        try:
            answer = self.execute(run_id=run_id, resume_run_id=resume_run_id, **job)
        except Exception as error:  # The worker must always report back.
            answer = self.save(run_id, job["agent"], job["access"], job["relative"], job["model"],
                               job["session"], None, resume_run_id, {"exit_code": None, "truncated": False},
                               "", str(error) or type(error).__name__)
        finally:
            answer = answer or {"run_id": run_id, "agent": job["agent"], "ok": False,
                                "error": "The agent run ended without a report"}
            # Move the run from running to undelivered in one step, so no tool call can see it finished
            # before the notification is queued, and each run ID is queued at most once.
            with self.lock:
                info = self.running.pop(run_id, None) or {"run_id": run_id, "agent": job["agent"]}
                notify = (self.on_finished is not None and run_id not in self.delivered
                          and run_id not in self.undelivered)
                if notify:
                    self.undelivered[run_id] = info
            if notify:
                try:
                    self.on_finished(answer)
                except Exception:
                    # Nothing will claim it, so release the report to the read tool instead.
                    with self.lock:
                        self.undelivered.pop(run_id, None)

    def execute(self, run_id, agent, access, relative, directory, prefix, session, model, prompt, env,
                timeout_seconds, cancel, resume_run_id):
        major = 2
        with tempfile.TemporaryDirectory(prefix="waifu-delegate-") as temporary:
            if agent == "opencode":
                probe = run_process([*prefix, "--version"], directory, env, 10, cancel)
                match = re.search(r"\bv?([12])\.\d+\.\d+\b", probe["output"])
                if probe["exit_code"] != 0 or not match:
                    raise ValueError("Could not confirm a supported OpenCode version")
                major = int(match.group(1))
                config = Path(temporary) / "opencode.json"
                config.write_text(json.dumps(opencode_config(access, major)), encoding="utf-8")
                env["OPENCODE_CONFIG"] = str(config)
                env.pop("OPENCODE_CONFIG_CONTENT", None)
            flags, input_text = invocation(agent, access, session, model, prompt, major)
            result = run_process([*prefix, *flags], directory, env, timeout_seconds, cancel,
                                 input_text=input_text, output_limit=AGENT_OUTPUT_LIMIT)
        report, new_session, agent_error = summarize_output(agent, result["output"])
        error = result.get("error") or agent_error
        if result["exit_code"] != 0 and not error:
            error = f"{AGENTS[agent]} exited with code {result['exit_code']}"
        if not report and not error:
            error = f"{AGENTS[agent]} did not produce a report"
        if not report:
            report = result["output"][-12000:].strip()
        return self.save(run_id, agent, access, relative, model, session, new_session, resume_run_id,
                         result, report, error)

    def save(self, run_id, agent, access, relative, model, session, new_session, resume_run_id,
             result, report, error):
        report = self.redact(report)
        record = {"run_id": run_id, "agent": agent, "access": access, "cwd": relative,
                  "workspace": str(self.workspace), "model": model, "session": new_session or session,
                  "resumable": bool(new_session or session), "completed": datetime.now(timezone.utc).isoformat(),
                  "ok": not error, "exit_code": result["exit_code"], "error": self.redact(str(error))[:4000] if error else None,
                  "report_truncated": result["truncated"] or len(report) > REPORT_LIMIT,
                  "report": report[:REPORT_LIMIT], "resumed_from": resume_run_id}
        target = self.directory / (run_id + ".json")
        staging = target.with_suffix(".tmp")
        staging.write_text(json.dumps(record, ensure_ascii=False), encoding="utf-8")
        staging.replace(target)
        # Built from the record directly: the run is still marked running until the worker exits.
        contents = record["report"]
        chunk = contents[:12000]
        answer = {**{key: record.get(key) for key in
                     ("run_id", "agent", "ok", "error", "exit_code", "resumable", "report_truncated")},
                  "report": chunk, "next_offset": len(chunk) if len(chunk) < len(contents) else None}
        if not answer["error"]:
            answer.pop("error")
        return answer
