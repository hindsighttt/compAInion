"""Recurring tasks for Cissia: "every day at nine, check the news", "every 30 minutes, ...".

The store is a JSON file next to the other voice-chat controls. Times are local and naive.
Nothing here talks to the model; voice_chat.py asks due() when she is idle and runs a turn.
"""

from datetime import datetime, timedelta
import json
import os
from pathlib import Path
import re
from time import monotonic
from uuid import uuid4

# Each run costs a model call and speech, so a runaway "every minute" task is refused.
MIN_INTERVAL_MINUTES = 5
MAX_INTERVAL_MINUTES = 7 * 24 * 60
MAX_TASKS = 25
# A run missed while compAInion was closed still happens if it is at most this late; older ones are skipped.
MISSED_GRACE = timedelta(hours=2)
DAYS = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")
CLOCK = re.compile(r"([01]?\d|2[0-3]):([0-5]\d)")


def normalize_schedule(schedule):
    """Validate a schedule and return it in canonical form. Raises ValueError with a sentence she can relay."""
    if not isinstance(schedule, dict) or not (len(schedule) == 1 or set(schedule) == {"daily_at", "days"}):
        raise ValueError("A schedule is exactly one of every_minutes, daily_at (with optional days) or once_at")
    if "every_minutes" in schedule:
        minutes = schedule["every_minutes"]
        if type(minutes) is not int or not MIN_INTERVAL_MINUTES <= minutes <= MAX_INTERVAL_MINUTES:
            raise ValueError(f"every_minutes must be a whole number from {MIN_INTERVAL_MINUTES} to {MAX_INTERVAL_MINUTES}")
        return {"every_minutes": minutes}
    if "daily_at" in schedule:
        match = CLOCK.fullmatch(str(schedule["daily_at"]).strip())
        if not match:
            raise ValueError("daily_at must be a 24-hour time like 09:00")
        days = schedule.get("days")
        if days is not None:
            if (not isinstance(days, list) or not days
                    or any(type(day) is not int or not 0 <= day <= 6 for day in days)):
                raise ValueError("days must be a list of 0 (Monday) to 6 (Sunday)")
            days = sorted(set(days))
        result = {"daily_at": f"{int(match[1]):02d}:{match[2]}"}
        if days and len(days) < 7:
            result["days"] = days
        return result
    if "once_at" in schedule:
        try:
            moment = datetime.fromisoformat(str(schedule["once_at"]))
        except ValueError as error:
            raise ValueError("once_at must be a local date and time like 2026-12-03T09:00") from error
        return {"once_at": moment.replace(tzinfo=None, microsecond=0).isoformat()}
    raise ValueError("A schedule is exactly one of every_minutes, daily_at (with optional days) or once_at")


def next_run(schedule, after):
    """First run strictly after `after`, or None when a one-time schedule has already passed."""
    if "every_minutes" in schedule:
        return (after + timedelta(minutes=schedule["every_minutes"])).replace(microsecond=0)
    if "once_at" in schedule:
        moment = datetime.fromisoformat(schedule["once_at"])
        return moment if moment > after else None
    hour, minute = map(int, schedule["daily_at"].split(":"))
    days = schedule.get("days")
    candidate = after.replace(hour=hour, minute=minute, second=0, microsecond=0)
    for _ in range(8):
        if candidate > after and (not days or candidate.weekday() in days):
            return candidate
        candidate += timedelta(days=1)
    raise ValueError("The schedule never fires")


def describe_schedule(schedule):
    if "every_minutes" in schedule:
        minutes = schedule["every_minutes"]
        if minutes % 60 == 0:
            hours = minutes // 60
            return "every hour" if hours == 1 else f"every {hours} hours"
        return f"every {minutes} minutes"
    if "once_at" in schedule:
        return "once at " + schedule["once_at"].replace("T", " ")
    days = schedule.get("days")
    when = f"at {schedule['daily_at']}"
    if not days:
        return f"every day {when}"
    if days == [0, 1, 2, 3, 4]:
        return f"on weekdays {when}"
    return f"on {', '.join(DAYS[day] for day in days)} {when}"


class ScheduledTasks:
    def __init__(self, path, clock=datetime.now):
        self.path = Path(path)
        self.clock = clock
        self.tasks = []
        self.stamp = None
        # Studio is C++ and reads this tab-separated mirror instead of the JSON. It asks for changes by dropping
        # one-line files ("pause ID", "resume ID", "delete ID") into the requests folder.
        self.mirror = self.path.with_name("scheduled-tasks.txt")
        self.requests = self.path.with_name("scheduled-requests")
        self.next_requests = 0.0
        self.load()
        self.write_mirror()

    def now(self):
        return self.clock().replace(microsecond=0)

    def write_mirror(self):
        rows = []
        for task in self.tasks:
            fields = (task["id"], "1" if task["enabled"] else "0", (task["next_run"] or "").replace("T", " "),
                      describe_schedule(task["schedule"]), task["name"])
            rows.append(chr(9).join(" ".join(field.split()) for field in fields))
        try:
            staging = self.mirror.with_name(f"{self.mirror.name}.{os.getpid()}.tmp")
            staging.write_text("".join(row + chr(10) for row in rows), encoding="utf-8")
            staging.replace(self.mirror)
        except OSError:
            pass  # The panel just shows the last list; the tasks themselves are unaffected.

    def apply_requests(self):
        """Carry out pause, resume and delete requests left by Studio. At most once a second."""
        now = monotonic()
        if now < self.next_requests or not self.requests.is_dir():
            return
        self.next_requests = now + 1.0
        for request in sorted(self.requests.glob("*.txt")):
            try:
                action, task_id = request.read_text(encoding="utf-8").split()
                request.unlink()
                if action == "delete":
                    self.remove(task_id)
                elif action in ("pause", "resume"):
                    self.set_enabled(task_id, action == "resume")
            except (OSError, ValueError):
                pass  # Unreadable, unknown or already-gone: discard it rather than retry forever.

    def load(self):
        """Read the file again if it changed. A missing or damaged file means no tasks."""
        try:
            stamp = self.path.stat().st_mtime_ns
        except OSError:
            self.tasks, self.stamp = [], None
            return
        if stamp == self.stamp:
            return
        try:
            raw = json.loads(self.path.read_text(encoding="utf-8-sig"))
            tasks = [task for task in raw["tasks"] if self.valid(task)]
        except (OSError, ValueError, KeyError, TypeError):
            tasks = []
        self.tasks, self.stamp = tasks, stamp

    @staticmethod
    def valid(task):
        try:
            return (isinstance(task["id"], str) and isinstance(task["name"], str)
                    and isinstance(task["prompt"], str) and task["prompt"].strip() != ""
                    and isinstance(task["enabled"], bool)
                    and normalize_schedule(task["schedule"]) == task["schedule"]
                    and (task["next_run"] is None or datetime.fromisoformat(task["next_run"]) is not None))
        except (KeyError, TypeError, ValueError):
            return False

    def save(self):
        staging = self.path.with_name(f"{self.path.name}.{os.getpid()}.tmp")
        self.path.parent.mkdir(parents=True, exist_ok=True)
        staging.write_text(json.dumps({"version": 1, "tasks": self.tasks}, indent=2), encoding="utf-8")
        staging.replace(self.path)
        self.stamp = self.path.stat().st_mtime_ns
        self.write_mirror()

    def list(self):
        self.apply_requests()
        self.load()
        return [dict(task) for task in self.tasks]

    def add(self, name, prompt, schedule, actions=False):
        self.load()
        if len(self.tasks) >= MAX_TASKS:
            raise ValueError(f"There are already {MAX_TASKS} scheduled tasks. Cancel one first.")
        if not isinstance(prompt, str) or not prompt.strip() or len(prompt) > 4000:
            raise ValueError("Describe the task in up to 4000 characters")
        schedule = normalize_schedule(schedule)
        first = next_run(schedule, self.now())
        if first is None:
            raise ValueError("That time has already passed")
        name = (name.strip() if isinstance(name, str) else "") or prompt.strip()
        task = {"id": uuid4().hex[:8], "name": name[:80], "prompt": prompt.strip(), "schedule": schedule,
                "actions": actions is True, "enabled": True, "next_run": first.isoformat(), "last_run": None}
        self.tasks.append(task)
        self.save()
        return dict(task)

    def remove(self, task_id):
        self.load()
        kept = [task for task in self.tasks if task["id"] != task_id]
        if len(kept) == len(self.tasks):
            raise ValueError("No scheduled task has that ID")
        self.tasks = kept
        self.save()

    def set_enabled(self, task_id, enabled):
        self.load()
        for task in self.tasks:
            if task["id"] != task_id:
                continue
            if enabled:
                # Starts from now, so it does not fire for a time that passed while it was off.
                following = next_run(task["schedule"], self.now())
                if following is None:
                    raise ValueError("That one-time task has already passed")
                task["next_run"] = following.isoformat()
            task["enabled"] = enabled
            self.save()
            return dict(task)
        raise ValueError("No scheduled task has that ID")

    def skip_missed(self):
        """At startup, push tasks that are too late (see MISSED_GRACE) to their next slot without running them."""
        self.load()
        now, changed = self.now(), False
        for task in self.tasks:
            if task["enabled"] and task["next_run"] and now - datetime.fromisoformat(task["next_run"]) > MISSED_GRACE:
                following = next_run(task["schedule"], now)
                task["next_run"] = following.isoformat() if following else None
                task["enabled"] = following is not None
                changed = True
        if changed:
            self.save()

    def due(self):
        """The oldest task whose time has come, or None. Its next run is saved before this returns,
        so a turn that fails or crashes is not retried on every idle tick."""
        self.apply_requests()
        self.load()
        now = self.now()
        ready = [task for task in self.tasks if task["enabled"] and task["next_run"]
                 and datetime.fromisoformat(task["next_run"]) <= now]
        if not ready:
            return None
        task = min(ready, key=lambda item: item["next_run"])
        following = next_run(task["schedule"], now)
        task["last_run"] = now.isoformat()
        task["next_run"] = following.isoformat() if following else None
        task["enabled"] = following is not None
        self.save()
        return dict(task)
