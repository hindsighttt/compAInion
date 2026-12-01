import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import voice_chat


class VoiceSettingsTest(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(patch.object(voice_chat, "VOICE_DIR", Path(directory)))
        self.controls = voice_chat.VOICE_DIR / "controls.cfg"
        self.voice_id = "ABCDEF0123456789ABCDEF0123456789"
        self.settings = voice_chat.VoiceSettings(
            volume=65, fish_model=1, fish_quality=2, fish_voice_reference=self.voice_id
        )

    def write_controls(self, fields):
        self.controls.write_text(" ".join(map(str, fields)) + "\n", encoding="utf-8")

    def test_missing_config(self):
        self.assertEqual(voice_chat.read_voice_settings(), voice_chat.VoiceSettings())

    def legacy_fields(self):
        # Older files ended at the Fish model settings, before speed, voice and later additions.
        return self.settings[:voice_chat.VoiceSettings._fields.index("fish_speed")]

    def test_legacy_config(self):
        self.write_controls((*self.legacy_fields(), self.voice_id))
        expected = self.settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_config_before_emotions(self):
        fields = self.settings._replace(wait_for_loop_end=0)
        self.write_controls(fields[:voice_chat.VoiceSettings._fields.index("emotions")])
        expected = fields._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_emotions_round_trip(self):
        settings = self.settings._replace(emotions=0)
        self.write_controls(settings)
        expected = settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_animation_control_round_trip(self):
        settings = self.settings._replace(animation_control=1)
        self.write_controls(settings)
        expected = settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_screen_access_round_trip(self):
        settings = self.settings._replace(animation_control=1, screen_access=1)
        self.write_controls(settings)
        expected = settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_clipboard_access_round_trip(self):
        settings = self.settings._replace(animation_control=1, screen_access=1, clipboard_access=1)
        self.write_controls(settings)
        expected = settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_shortcut_modifiers_survive_device_change(self):
        settings = self.settings._replace(talk_key=32, mute_voice_key=345, talk_modifiers=5, mute_voice_modifiers=0)
        self.write_controls(settings)
        self.write_controls(voice_chat.read_voice_settings()._replace(device=2))
        expected = settings._replace(device=2, fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_corner_peek_talk_state(self):
        state = self.controls.with_name("talk.txt")
        for contents, mode, expected in (
            ("1\n", 1, (1, True)),
            ("1\n", 0, (0, False)),
            ("0 1\n", 0, (voice_chat.CORNER_PEEK_TALK_MODE, False)),
            ("1 1\n", 0, (voice_chat.CORNER_PEEK_TALK_MODE, True)),
            ("1 1\n", 2, (2, True)),
            ("0\n", 0, (0, False)),
        ):
            with self.subTest(contents=contents, mode=mode):
                state.write_text(contents, encoding="utf-8")
                self.assertEqual(voice_chat.read_talk_state(state, mode), expected)

    def test_earlier_emotion_format_keeps_toggle(self):
        # A short-lived format also saved a body blend value after the toggle; it is ignored now.
        self.write_controls((*self.settings._replace(emotions=0), 35))
        expected = self.settings._replace(emotions=0, fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_legacy_config_without_voice_id(self):
        self.write_controls(self.legacy_fields())
        expected = self.settings._replace(fish_voice_reference=voice_chat.VoiceSettings().fish_voice_reference)
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_new_config_round_trip(self):
        settings = self.settings._replace(fish_speed=1.35, wait_for_loop_end=0)
        self.write_controls(settings)
        expected = settings._replace(fish_voice_reference=self.voice_id.lower())
        self.assertEqual(voice_chat.read_voice_settings(), expected)

    def test_invalid_speed_preserves_other_settings(self):
        expected = self.settings._replace(fish_voice_reference=self.voice_id.lower())
        for speed in ("invalid", "nan", "inf"):
            with self.subTest(speed=speed):
                self.write_controls(self.settings._replace(fish_speed=speed))
                self.assertEqual(voice_chat.read_voice_settings(), expected)


if __name__ == "__main__":
    unittest.main()
