"""Run installed coding CLIs and retain their reports and resumable session IDs."""

import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
from threading import Event, RLock, Thread
from datetime import datetime, timezone
from uuid import uuid4

from approvals import ApprovalRequest, duration
from common import replace_file
from desktop_process import run_process, tool_path


AGENTS = {"claude": "Claude Code", "codex": "Codex", "opencode": "OpenCode"}
ID = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_-]{0,127}\Z")
MODEL = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9._/#:-]{0,119}\Z")
REPORT_LIMIT = 200_000
AGENT_OUTPUT_LIMIT = 2 * 1024 * 1024
PENDING_NOTE = ("Finished. Its report is being delivered to you as a background notification. "
                "Do not describe its results until that notification arrives.")


def command_prefix(agent):
    if sys.platform != "win32":
        found = shutil.which(agent, path=tool_path())
        return [found] if found else None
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
                   # Streamed so the session ID is known from the first line, even if the run is stopped.
                   "--output-format", "stream-json", "--verbose", "--tools", allowed]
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


def summarize_output(agent, output, head=""):
    report = []
    errors = []
    session = None
    partial = ""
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
        elif agent == "claude":
            if kind == "system" and event.get("subtype") == "init":
                session = event.get("session_id") or session
            elif kind == "assistant":
                content = (event.get("message") or {}).get("content")
                text = "".join(block.get("text", "") for block in content
                               if isinstance(block, dict) and block.get("type") == "text") if isinstance(content, list) else ""
                partial = text.strip() or partial
            elif kind == "result":
                session = event.get("session_id") or session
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
    if not report and partial:
        # A run stopped part-way has no final result; what it last said is the best report there is.
        report.append(partial)
    if (not isinstance(session, str) or not ID.fullmatch(session)) and head:
        # Long output is truncated from the front, but the session ID is announced at the very start.
        session = summarize_output(agent, head)[1]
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
        self.lock = RLock()
        self.running = {}
        # Per running run: its stop event and any follow-up waiting to start once it ends.
        self.controls = {}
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
                raise ValueError("That agent run is still in progress. Use interrupt_coding_task to stop it "
                                 "or send it a follow-up; its report arrives when it finishes.")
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
        if not confirm(ApprovalRequest(
                f"Send this task to {AGENTS[agent]}?\n\nFolder: {directory}\n"
                f"{description}\n{model_text}Timeout: {timeout_seconds} seconds\n\n{task}",
                title=f"Send this task to {AGENTS[agent]}?", allow="Send task",
                facts=[("Folder", directory),
                       ("Access", "Look and report, by its review permissions" if access == "review" else "Edit files and run commands, as its settings allow"),
                       *([("Model", model)] if model else []), ("Stops after", duration(timeout_seconds))],
                block=("text", task))):
            return {"error": "User declined this delegation", "approved": False}
        if self.resolve(relative) != directory:
            raise ValueError("Agent working directory changed while approval was pending")
        self.directory.mkdir(parents=True, exist_ok=True)
        env = {key: value for key, value in os.environ.items()
               if key.upper() not in {"DEEPSEEK_API_KEY", "FISH_API_KEY", "WAIFU_ACCOUNT_TOKEN", "TAVILY_API_KEY", "BRAVE_SEARCH_API_KEY", "EXA_API_KEY", "CLAUDECODE",
                                      "CODEX_APP_TOOLS_PIPE_PATH", "CODEX_THREAD_ID",
                                      "CODEX_TOOL_CALL_ID", "CODEX_SESSION_ID"}}
        env["PATH"] = tool_path()  # The npm ones look for Node there.
        run_id = uuid4().hex
        self.start(run_id, cancel, agent=agent, access=access, relative=relative, directory=directory,
                   prefix=prefix, session=session, model=model, prompt=self.wrap_task(task, access), env=env,
                   timeout_seconds=timeout_seconds, resume_run_id=resume_run_id)
        return {"approved": True, "status": "running", "run_id": run_id, "agent": agent,
                "note": f"{AGENTS[agent]} is working in the background. Tell the user it was launched and "
                        "end your turn. Do not wait, poll, or guess at its results; its report is delivered "
                        "automatically as a background notification when it finishes. To steer or stop it "
                        "meanwhile, use interrupt_coding_task."}

    @staticmethod
    def wrap_task(task, access):
        prompt = (task + "\n\nUse the current workspace. Return a report covering results, files changed, "
                  "checks actually run, and any blockers. Do not publish, deploy, or contact third parties "
                  "as part of this task unless the user separately authorizes it.")
        if access == "review":
            prompt += "\nReview only. Do not edit files or run commands that make changes."
        return prompt

    def start(self, run_id, cancel, **job):
        """Register a run and start its worker thread. `cancel` is the session-level cancellation."""
        stop = Event()
        info = {"run_id": run_id, "agent": job["agent"], "access": job["access"], "cwd": job["relative"],
                "started": datetime.now(timezone.utc).isoformat()}
        if job["resume_run_id"]:
            info["resumed_from"] = job["resume_run_id"]
        with self.lock:
            self.running[run_id] = info
            self.controls[run_id] = {"stop": stop, "cancel": cancel, "job": dict(job),
                                     "followup": None, "followup_id": None}
        Thread(target=self.background, kwargs=dict(job, run_id=run_id,
                                                   cancel=lambda: stop.is_set() or cancel(), stopped=stop.is_set),
               name=f"agent-{job['agent']}-{run_id[:8]}", daemon=True).start()

    def interrupt(self, confirm, _cancel, run_id, follow_up=None, stop=True):
        """Stop a running run, send it a follow-up, or both.

        Neither CLI accepts new input mid-turn in the headless mode used here, so a follow-up is delivered by
        ending the run and resuming its session with the new message. With stop=False the follow-up is held and
        resumes the session once the run finishes on its own.
        """
        if not isinstance(run_id, str) or not re.fullmatch(r"[a-f0-9]{32}", run_id):
            raise ValueError("Choose a run ID of a run that is still in progress")
        if follow_up is not None and (not isinstance(follow_up, str) or len(follow_up) > 8000 or "\x00" in follow_up):
            raise ValueError("A follow-up must be text of up to 8,000 characters")
        follow_up = (follow_up or "").strip() or None
        if not isinstance(stop, bool):
            raise ValueError("stop must be true or false")
        if not stop and not follow_up:
            raise ValueError("Nothing to do: give a follow-up, or leave stop on to interrupt the run")
        with self.lock:
            if run_id not in self.controls:
                raise ValueError("That run is not in progress. If it just finished, wait for its report and "
                                 "resume it with delegate_coding_task.")
            agent = self.running[run_id]["agent"]
        if follow_up and not confirm(ApprovalRequest(
                f"Send this follow-up to {AGENTS[agent]}{' and interrupt it' if stop else ' once it finishes'}?\n\n{follow_up}",
                title=f"Send this to {AGENTS[agent]}?", allow="Send it",
                facts=[("When", "Now, interrupting its work" if stop else "Once it finishes")], block=("text", follow_up))):
            return {"error": "User declined this follow-up", "approved": False}
        with self.lock:
            control = self.controls.get(run_id)
            if control is None:
                raise ValueError("That run finished while waiting for approval. Wait for its report and "
                                 "resume it with delegate_coding_task.")
            result = {"approved": True, "run_id": run_id, "stopping": stop}
            if follow_up:
                combined = (control["followup"] + "\n\n" + follow_up) if control["followup"] else follow_up
                if len(combined) > 8000:
                    raise ValueError("Too many queued follow-ups; wait for the run to pick them up")
                control["followup"] = combined
                control["followup_id"] = control["followup_id"] or uuid4().hex
                result["follow_up_run_id"] = control["followup_id"]
            if stop:
                control["stop"].set()
        result["note"] = ("Stopping the run now. " if stop else "") + (
            "The follow-up resumes the same session as soon as it ends, as the run named in follow_up_run_id; "
            "only that run's report will be delivered. Tell the user and end your turn."
            if follow_up else "Its report, with whatever it had done so far, is delivered as a background "
                              "notification. Tell the user and end your turn.")
        return result

    def background(self, run_id, resume_run_id, **job):
        stopped = job.pop("stopped", None)
        answer = None
        try:
            answer = self.execute(run_id=run_id, resume_run_id=resume_run_id, stopped=stopped, **job)
        except Exception as error:  # The worker must always report back.
            answer = self.save(run_id, job["agent"], job["access"], job["relative"], job["model"],
                               job["session"], None, resume_run_id, {"exit_code": None, "truncated": False},
                               "", str(error) or type(error).__name__)
        finally:
            answer = answer or {"run_id": run_id, "agent": job["agent"], "ok": False,
                                "error": "The agent run ended without a report"}
            self.finish(run_id, answer)

    def finish(self, run_id, answer):
        with self.lock:
            control = self.controls.pop(run_id, None)
            follow = control["followup"] if control else None
            session = self.saved_session(run_id) if follow else None
            if follow and session and not control["cancel"]():
                # Chain the follow-up onto the same session. It is registered before this run leaves
                # `running`, so active() never dips to zero, and this run's own notification is replaced by
                # the follow-up's report.
                self.running.pop(run_id, None)
                job = dict(control["job"], session=session, prompt=self.wrap_task(follow, control["job"]["access"]),
                           resume_run_id=run_id)
                self.start(control["followup_id"], control["cancel"], **job)
                return
            if follow:
                answer = dict(answer, error=((answer.get("error") or "") + " The queued follow-up could not "
                              "be sent because this run has no resumable session.").strip(), ok=False)
            # Move the run from running to undelivered in one step, so no tool call can see it finished
            # before the notification is queued, and each run ID is queued at most once.
            info = self.running.pop(run_id, None) or {"run_id": run_id, "agent": answer.get("agent")}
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

    def saved_session(self, run_id):
        try:
            session = json.loads((self.directory / (run_id + ".json")).read_text(encoding="utf-8")).get("session")
        except (OSError, ValueError):
            return None
        return session if isinstance(session, str) and ID.fullmatch(session) else None

    def execute(self, run_id, agent, access, relative, directory, prefix, session, model, prompt, env,
                timeout_seconds, cancel, resume_run_id, stopped=None):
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
        report, new_session, agent_error = summarize_output(agent, result["output"], result.get("head", ""))
        error = result.get("error") or agent_error
        if result.get("error") and stopped and stopped():
            error = "Stopped on request before it finished; the report is what it had done so far."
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
        replace_file(self.directory / (run_id + ".json"), json.dumps(record, ensure_ascii=False))
        # Built from the record directly: the run is still marked running until the worker exits.
        contents = record["report"]
        chunk = contents[:12000]
        answer = {**{key: record.get(key) for key in
                     ("run_id", "agent", "ok", "error", "exit_code", "resumable", "report_truncated")},
                  "report": chunk, "next_offset": len(chunk) if len(chunk) < len(contents) else None}
        if not answer["error"]:
            answer.pop("error")
        return answer
