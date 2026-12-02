from datetime import datetime, timedelta
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from desktop_agent import DesktopTools
from scheduled_tasks import ScheduledTasks, describe_schedule, next_run, normalize_schedule

# 2026-12-02 is a Wednesday.
NOW = datetime(2026, 12, 2, 10, 0, 0)


class Clock:
    def __init__(self, value):
        self.value = value

    def __call__(self):
        return self.value


class ScheduleMath(unittest.TestCase):
    def test_daily_before_and_after_the_time(self):
        schedule = normalize_schedule({"daily_at": "9:30"})
        self.assertEqual(schedule, {"daily_at": "09:30"})
        self.assertEqual(next_run(schedule, NOW), datetime(2026, 12, 3, 9, 30))
        self.assertEqual(next_run(schedule, NOW.replace(hour=8)), datetime(2026, 12, 2, 9, 30))
        # Exactly on the time is already past: it must not fire twice.
        self.assertEqual(next_run(schedule, NOW.replace(hour=9, minute=30)), datetime(2026, 12, 3, 9, 30))

    def test_weekday_filter(self):
        weekdays = normalize_schedule({"daily_at": "07:00", "days": [4, 0, 1, 2, 3]})
        friday_evening = datetime(2026, 12, 4, 20, 0)
        self.assertEqual(next_run(weekdays, friday_evening), datetime(2026, 12, 7, 7, 0))  # Monday
        self.assertEqual(describe_schedule(weekdays), "on weekdays at 07:00")
        self.assertEqual(normalize_schedule({"daily_at": "07:00", "days": list(range(7))}), {"daily_at": "07:00"})

    def test_interval_and_one_time(self):
        self.assertEqual(next_run({"every_minutes": 30}, NOW), NOW + timedelta(minutes=30))
        once = normalize_schedule({"once_at": "2026-12-02T17:00"})
        self.assertEqual(next_run(once, NOW), datetime(2026, 12, 2, 17, 0))
        self.assertIsNone(next_run(once, datetime(2026, 12, 2, 18, 0)))

    def test_rejects_bad_schedules(self):
        for bad in ({}, {"every_minutes": 1}, {"every_minutes": 30.5}, {"every_minutes": True},
                    {"daily_at": "25:00"}, {"daily_at": "9am"}, {"daily_at": "09:00", "days": [7]},
                    {"daily_at": "09:00", "days": []}, {"every_minutes": 30, "daily_at": "09:00"},
                    {"once_at": "tomorrow"}, "daily", None):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                normalize_schedule(bad)


class Store(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "scheduled-tasks.json"
        self.clock = Clock(NOW)
        self.tasks = ScheduledTasks(self.path, self.clock)

    def test_due_runs_once_and_advances_before_returning(self):
        task = self.tasks.add("News", "Tell me the news", {"every_minutes": 30})
        self.assertIsNone(self.tasks.due())
        self.clock.value = NOW + timedelta(minutes=31)
        due = self.tasks.due()
        self.assertEqual(due["id"], task["id"])
        self.assertIsNone(self.tasks.due())  # Already advanced, so an idle tick does not repeat it.
        self.assertEqual(self.tasks.list()[0]["next_run"], (self.clock.value + timedelta(minutes=30)).isoformat())
        # A late run does not pile up missed slots.
        self.clock.value += timedelta(hours=5)
        self.assertIsNotNone(self.tasks.due())
        self.assertIsNone(self.tasks.due())

    def test_one_time_task_disables_itself(self):
        self.tasks.add("", "Remind me", {"once_at": "2026-12-02T11:00"})
        self.clock.value = NOW + timedelta(hours=1, minutes=1)
        self.assertIsNotNone(self.tasks.due())
        saved = self.tasks.list()[0]
        self.assertFalse(saved["enabled"])
        self.assertIsNone(self.tasks.due())
        self.assertEqual(saved["name"], "Remind me")

    def test_survives_restart_and_reads_outside_edits(self):
        task = self.tasks.add("Daily", "Check the weather", {"daily_at": "09:00"}, actions=True)
        reopened = ScheduledTasks(self.path, self.clock)
        self.assertEqual(reopened.list(), [task])
        self.assertTrue(task["actions"])
        reopened.set_enabled(task["id"], False)
        self.clock.value = datetime(2026, 12, 3, 12, 0)
        self.assertIsNone(self.tasks.due())  # self.tasks sees the other instance's change.
        self.assertFalse(self.tasks.list()[0]["enabled"])

    def test_pause_resume_and_remove(self):
        task = self.tasks.add("", "Do a thing", {"every_minutes": 60})
        self.tasks.set_enabled(task["id"], False)
        self.clock.value = NOW + timedelta(hours=3)
        self.assertIsNone(self.tasks.due())
        self.tasks.set_enabled(task["id"], True)
        self.assertIsNone(self.tasks.due())  # Resuming starts from now, not from the missed time.
        self.tasks.remove(task["id"])
        self.assertEqual(self.tasks.list(), [])
        with self.assertRaises(ValueError):
            self.tasks.remove(task["id"])

    def test_missed_runs_within_grace_still_happen_older_are_skipped(self):
        recent = self.tasks.add("Recent", "A", {"daily_at": "09:00"})
        old = self.tasks.add("Old", "B", {"daily_at": "07:00"})
        self.clock.value = datetime(2026, 12, 3, 9, 30)  # Recent is 30 minutes late, old is 2 h 30 late.
        self.tasks.skip_missed()
        due = self.tasks.due()
        self.assertEqual(due["id"], recent["id"])
        self.assertIsNone(self.tasks.due())
        skipped = next(task for task in self.tasks.list() if task["id"] == old["id"])
        self.assertEqual(skipped["next_run"], datetime(2026, 12, 4, 7, 0).isoformat())

    def test_studio_mirror_and_requests(self):
        first = self.tasks.add("Morning\tnews", "A", {"daily_at": "09:00"})
        second = self.tasks.add("Check", "B", {"every_minutes": 30})
        rows = [line.split("\t") for line in self.tasks.mirror.read_text(encoding="utf-8").splitlines()]
        self.assertEqual([row[0] for row in rows], [first["id"], second["id"]])
        self.assertEqual(rows[0][1:], ["1", "2026-12-03 09:00:00", "every day at 09:00", "Morning news"])
        requests = self.tasks.requests
        requests.mkdir()
        (requests / "1.txt").write_text(f"pause {first['id']}\n", encoding="utf-8")
        (requests / "2.txt").write_text(f"delete {second['id']}\n", encoding="utf-8")
        (requests / "3.txt").write_text("delete nonsense\n", encoding="utf-8")
        self.tasks.next_requests = 0
        remaining = self.tasks.list()
        self.assertEqual([(task["id"], task["enabled"]) for task in remaining], [(first["id"], False)])
        self.assertEqual(list(requests.glob("*.txt")), [])
        self.assertTrue(self.tasks.mirror.read_text(encoding="utf-8").split("\t")[1] == "0")

    def test_damaged_file_means_no_tasks(self):
        self.path.write_text("{not json", encoding="utf-8")
        self.assertEqual(ScheduledTasks(self.path, self.clock).list(), [])

    def test_limits(self):
        with self.assertRaises(ValueError):
            self.tasks.add("x", "   ", {"every_minutes": 30})
        with self.assertRaises(ValueError):
            self.tasks.add("x", "y", {"once_at": "2026-12-01T09:00"})


class VoiceTools(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        folder = Path(self.directory.name)
        self.answers = []
        self.desktop = DesktopTools(folder, folder / "voice" / "actions.jsonl",
                                    approval=lambda summary, cancelled: self.answers.pop(0))
        (folder / "voice").mkdir(exist_ok=True)

    def run_tool(self, tool, **args):
        return self.desktop.execute(tool, args, lambda _: None, lambda: False)

    def test_schedule_asks_first_and_declining_saves_nothing(self):
        self.answers = [False]
        result = self.run_tool("schedule_task", prompt="Check the news", daily_at="09:00")
        self.assertEqual(result["approved"], False)
        self.assertEqual(self.run_tool("list_scheduled_tasks")["tasks"], [])

    def test_schedule_list_pause_cancel(self):
        self.answers = [True]
        created = self.run_tool("schedule_task", prompt="Check the news", name="News", every_minutes=30)["task"]
        self.assertEqual(created["when"], "every 30 minutes")
        self.assertFalse(created["can_act"])
        self.assertEqual(len(self.run_tool("list_scheduled_tasks")["tasks"]), 1)
        self.assertFalse(self.run_tool("pause_scheduled_task", id=created["id"])["task"]["enabled"])
        self.assertEqual(self.run_tool("cancel_scheduled_task", id=created["id"]), {"cancelled": created["id"]})

    def test_invalid_schedule_is_refused_without_asking(self):
        # No answer queued: asking for approval would raise IndexError.
        self.assertIn("error", self.run_tool("schedule_task", prompt="Spam", every_minutes=1))
        self.assertIn("error", self.run_tool("schedule_task", prompt="Never", every_minutes=30, daily_at="09:00"))
        self.assertIn("error", self.run_tool("schedule_task", prompt="Past", once_at="2020-01-01T09:00"))


if __name__ == "__main__":
    unittest.main()
