# Dictation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Hold or toggle a global shortcut, talk, and the words are pasted into the app in front.

**Architecture:** The C++ app watches the shortcut and writes its state to a small control file. The Python voice process records on its own thread, transcribes with the recognizer that is already loaded, and pastes. The dictated text stays inside the Python process; only flags cross between the two.

**Tech Stack:** C++20, Win32, GLFW, Dear ImGui; Python 3 with ctypes, numpy, sounddevice, sherpa-onnx; `unittest`.

**Spec:** `docs/superpowers/specs/2026-12-22-dictation-design.md`

## Global Constraints

- Studio UI stays on Dear ImGui.
- Dictated text is never written to disk, except to `live-transcript.txt` when "Show what I'm saying" is on. Never print or log it.
- No code copied from FluidVoice (GPL-3.0).
- No new dependencies and no extra model download or second model load.
- Never send Enter.
- Values: 300 ms minimum hold, 200 ms tail after release, 500 ms before restoring the clipboard, 2 s limit on waiting for modifiers.
- Commits carry no AI co-author trailer.
- Work in a git worktree on a branch named `dictation`, cut from `main`. The main checkout has unfinished edits to `main.cpp`, `tuning_panel.hpp` and `studio_ui/` (a custom title bar) that must not be touched or committed.
- Run Python tests from `tools/` with the main checkout's `build/stt-venv/Scripts/python.exe -m unittest <module>`.

## Review Focus

- The user copies something else within 500 ms of the paste: their new copy survives. (Task 1)
- Two dictations pasted within 500 ms: the clipboard from before the first one comes back. (Task 1)
- A bare modifier such as Right Ctrl is the shortcut and the user presses Right Ctrl+C: nothing is recorded or pasted. (Task 4)
- She is thinking or speaking when dictation starts: it still records and pastes, and her reply is not cancelled. (Task 3)
- The microphone is muted for her, or she is in Always mode: dictation works and she hears none of it. (Task 3)

## Files

| File | Responsibility |
| --- | --- |
| `tools/paste_text.py` (new) | Clipboard save, write, restore, and the Ctrl+V key press |
| `tools/dictation.py` (new) | Recording thread, delivery thread, last dictation |
| `tools/live_transcript.py` | On-screen notices |
| `tools/speech_to_text.py`, `tools/voice_chat.py` | Share the recognizer, keep dictation away from her |
| `src/dictation_shortcut.hpp` (new) | Shortcut rules, no Win32 |
| `src/tuning_panel.*`, `src/studio_ui/settings_panel.cpp` | Settings and control files |
| `src/desktop_overlay.*`, `src/main.cpp` | Key reservation, tray, notices, quiet voice |

Control files, all in the voice folder:

| File | Written by | Content |
| --- | --- | --- |
| `dictation.cfg` | C++ | `<mode> <key> <modifiers>`; mode 0 Hold, 1 Toggle |
| `dictation.txt` | C++ | `<id> recording`, `<id> stop` or `<id> cancel`; a new id for each recording |
| `dictation-copy.txt` | C++ | `<id>`, a new id for each "Copy last dictation" |
| `dictation-available.txt` | Python | `1` once there is a last dictation, else `0` |

---

### Task 1: Paste into the app in front

**Files:** Create `tools/paste_text.py`, `tools/test_paste_text.py`

**Interfaces — Produces:**

```python
class Outcome(Enum): PASTED; COPIED; BLOCKED      # COPIED: nothing in front takes text
class WindowsClipboard:
    def sequence(self) -> int
    def snapshot(self) -> list[tuple[int, bytes]] | None   # None: cannot be saved
    def write_text(self, text: str, private: bool) -> int  # returns the new sequence
    def restore(self, saved: list[tuple[int, bytes]]) -> None
class WindowsKeyboard:
    def accepts_text(self) -> bool       # False: desktop, taskbar or no window in front
    def elevated(self) -> bool           # front app is administrator and we are not; unknown is False
    def modifiers_held(self) -> bool     # Shift, Alt or Win
    def send_paste(self) -> bool         # Ctrl+V; False if Windows rejected any event
class Paster:
    def __init__(self, clipboard=None, keyboard=None, sleep=time.sleep, restore_delay=0.5, modifier_limit=2.0)
    def paste(self, text: str) -> Outcome
    def copy(self, text: str) -> None    # private=False, cancels a pending restore
```

- [ ] **Step 1: Write failing tests** with fake clipboard and keyboard objects that record calls. Use `restore_delay=0.05`.

```python
test_restores_clipboard_after_paste            # "old" -> paste("hi") -> PASTED, sent once, "old" is back
test_text_is_private                           # write_text called with private=True
test_newer_copy_is_kept                        # another write before the delay -> that write stays
test_two_quick_pastes_restore_the_first_original   # "old", paste("a"), paste("b") -> "old"
test_unsaveable_clipboard_still_pastes         # snapshot() is None -> PASTED, restore never called
test_desktop_in_front_keeps_text               # accepts_text False -> COPIED, nothing sent, text stays
test_blocked_paste_keeps_text                  # elevated True, and separately send_paste False -> BLOCKED, text stays
test_waits_for_modifiers                       # held for two polls -> sent only after release
test_held_modifier_gives_up_after_limit        # always held, modifier_limit=0.05 -> still sent
test_copy_is_not_undone_by_pending_restore     # paste("a"), copy("a") at once -> "a" stays after the delay
```

- [ ] **Step 2:** Run `-m unittest test_paste_text`. Expected: import error.
- [ ] **Step 3: Implement.** Decisions that matter:
  - Open the clipboard with a message-only window (`HWND_MESSAGE`) as owner. With no owner, `SetClipboardData` can fail after `EmptyClipboard`. Retry opening 20 times, 25 ms apart, as `clipboard_tools.Clipboard` does.
  - `snapshot` copies every memory-backed format. Skip handle formats: 2, 3, 9, 14, 0x80–0x8E, 0x300–0x3FF. Return `None` above 64 MB, or when formats exist but none could be read. An empty clipboard is `[]`.
  - `private=True` also sets the registered formats `ExcludeClipboardContentFromMonitorProcessing`, `CanIncludeInClipboardHistory` (DWORD 0) and `CanUploadToCloudClipboard` (DWORD 0).
  - Windows with nothing to paste into: classes `Progman`, `WorkerW`, `Shell_TrayWnd`, `Shell_SecondaryTrayWnd`.
  - `send_paste` uses `SendInput` with scan codes and sends no Ctrl events if the user already holds Ctrl.
  - Check `elevated()` explicitly: Windows does not reliably report input it drops for an administrator window.
  - Restore on a timer thread, guarded by a lock, only when `sequence()` still equals the value `write_text` returned.
- [ ] **Step 4:** Run the tests. Expected: 10 pass.
- [ ] **Step 5:** Check it for real: copy an image, run a one-line script that sleeps 3 s and pastes "test" with Notepad in front, then paste into Paint. The image must still be there, and "test" must not appear in Win+V.
- [ ] **Step 6:** Commit `Add clipboard-safe text pasting`.

### Task 2: Record and deliver a dictation

**Files:** Create `tools/dictation.py`, `tools/test_dictation.py`. Modify `tools/live_transcript.py`, `tools/test_live_transcript.py`

**Interfaces**
- Consumes: `Paster`, `Outcome` (Task 1); `decode_long`, `shared_microphone_settings`, `RATE` from `speech_to_text`; `latest_samples` and `LiveTranscript` from `live_transcript`.
- Produces:

```python
class LiveTranscript:
    def notice(self, text: str) -> None   # publishes kind "notice", also when the preview is turned off
class Dictation:
    def __init__(self, directory: Path, device: Callable[[], int | None], on_meter, paster=None, open_stream=None)
    def start(self, decode, live) -> None      # resets the control files, starts both threads
    @property
    def active(self) -> bool                   # from the first sample until the microphone closes
    def close(self) -> None                    # stops, discards a recording in progress, joins
```

- [ ] **Step 1: Write failing tests** with a fake stream, a fake paster and `decode=lambda samples: "hello"`.

```python
test_records_until_stop_and_pastes      # "1 recording", then "1 stop" -> paste("hello") once
test_keeps_tail_after_stop              # samples arriving within 200 ms of stop reach decode
test_cancel_discards                    # "1 cancel" -> decode and paste never called
test_state_left_from_last_session_is_ignored    # file says "7 recording" before start() -> no recording
test_silence_is_not_decoded             # RMS below 0.001 -> no decode, no paste
test_empty_text_is_not_pasted           # decode returns "" -> no paste, last dictation unchanged
test_second_recording_while_first_decodes       # slow decode -> both pasted, in order
test_copy_last                          # after a paste, new id in dictation-copy.txt -> copy("hello")
test_available_flag                     # "0" after start(), "1" after the first dictation
test_failed_paste_shows_notice_and_keeps_last   # BLOCKED -> notice, copy last still works
test_microphone_error_shows_notice      # open_stream raises OSError -> notice, next recording works
test_text_never_reaches_disk            # preview off: no file in directory contains "hello"
```

  In `test_live_transcript.py`: `test_notice_shows_with_preview_off`.
- [ ] **Step 2:** Run both modules. Expected: the new tests fail.
- [ ] **Step 3: Implement.**
  - Capture thread: polls the control files every 20 ms, opens its own shared microphone stream (same settings as `listen`'s `open_input`), feeds the meter, and offers the preview with `live.due()` / `live.offer(latest_samples(...))`.
  - Delivery thread: takes finished recordings from a queue, runs `decode_long`, stores the last text, then pastes.
  - On success call `live.finish(text)`. On cancel, silence or empty text call `live.clear()`.
  - An exception in either thread is printed to stderr without the text, and the thread keeps running.
  - Notices, exact copy:
    - `COPIED`: `Nothing to paste into. Your words are copied, press Ctrl+V.`
    - `BLOCKED`: `Couldn't paste here. Your words are copied, press Ctrl+V.`
    - Microphone: `Microphone unavailable.`
- [ ] **Step 4:** Run both modules. Expected: pass.
- [ ] **Step 5:** Commit `Record and deliver dictation`.

### Task 3: Keep dictation apart from her

**Files:** Modify `tools/speech_to_text.py` (`listen`), `tools/voice_chat.py` (`converse`), `tools/test_microphone_capture.py`

**Interfaces**
- Consumes: `Dictation` (Task 2).
- Produces: `listen(..., live=None, dictation=None)`. It calls `dictation.start(decode, live)` once the recognizer is loaded and `dictation.close()` on exit.

- [ ] **Step 1: Write failing tests** in `test_microphone_capture.py`, with a real `Dictation` and fake streams.

```python
test_dictation_records_during_a_reply           # on_final blocks; dictate meanwhile -> pasted before the reply ends, reply completes
test_dictation_is_not_sent_to_her               # Always mode -> on_final never receives the dictated text
test_dictation_works_with_microphone_muted      # is_muted True -> pasted
```

- [ ] **Step 2:** Run the module. Expected: `listen()` rejects `dictation`.
- [ ] **Step 3: Implement.**
  - Wrap `decode` in the existing lock when `live` or `dictation` is given.
  - In `read_controls`, report muted while `dictation.active`, unless computer audio is in use. This closes her microphone and drops half-heard speech.
  - In `converse`, build `Dictation(VOICE_DIR, ...)` only for microphone sessions, with the same device choice as `input_controls`.
  - `next_report` returns `None` while `dictation.active`, so no agent report or scheduled task starts mid-sentence.
  - `listen_status` shows `Dictating` instead of `Microphone muted` while `dictation.active`.
- [ ] **Step 4:** Run every `test_*.py` for speech: `test_paste_text test_dictation test_microphone_capture test_live_transcript test_voice_settings test_system_audio`. Expected: pass.
- [ ] **Step 5:** Commit `Run dictation beside the conversation`.

### Task 4: Shortcut and settings

**Files:** Create `src/dictation_shortcut.hpp`. Modify `src/tuning_panel.hpp`, `src/tuning_panel.cpp`, `src/studio_ui/settings_panel.cpp`, `src/desktop_overlay.hpp`, `src/desktop_overlay.cpp`, `src/main.cpp`

**Interfaces — Produces:**

```cpp
// dictation_shortcut.hpp
bool validDictationShortcut(Shortcut shortcut);
enum class DictationEvent { None, Start, Stop, Cancel };
class DictationTrigger {
public:
    // toggle: false Hold, true Toggle. otherKey: a key that is not part of the shortcut is down.
    DictationEvent update(bool down, bool otherKey, bool modifierOnly, bool toggle, double now);
    [[nodiscard]] bool recording() const;
};
// desktop_overlay.hpp
class ReservedHotkey {  // Keeps the shortcut's key from also reaching the app in front.
public:
    ~ReservedHotkey();
    void update(Shortcut shortcut);  // Unknown releases it
};
[[nodiscard]] static bool DesktopOverlay::otherKeyDown(Shortcut shortcut);
// VoiceControls
int dictationMode = 0;
Shortcut dictationShortcut{GLFW_KEY_UNKNOWN, 0};
void updateDictation(bool blocked, double now);
[[nodiscard]] bool dictating() const;
[[nodiscard]] bool dictationQuiet(double now) const;  // while dictating and 300 ms after
void requestDictationCopy() const;
bool dictationAvailable = false;                      // refreshed in sampleStatus
```

- [ ] **Step 1: Write a failing check** `verifyDictation()` in `main.cpp`, called beside `verifyTranscript()`. It throws unless:
  - Hold: down at 0.0 gives `Start`; up at 0.2 gives `Cancel`; down at 1.0 and up at 1.5 give `Start`, `Stop`.
  - Toggle: press gives `Start`, release `None`, next press `Stop`.
  - Modifier only: `Start`, then `otherKey` true gives `Cancel`, and nothing restarts until the key is released.
  - A key that was already down on the first update does not start a recording.
  - Valid: none, Right Ctrl, F8, Ctrl+Alt+D, Pause. Not valid: D, Shift+D, Space, Enter.
- [ ] **Step 2:** Build, then run `compAInion.exe --live --smoke-test`. Expected: the build fails on the missing header.
- [ ] **Step 3: Implement the shortcut.**
  - Valid shortcuts: none, a lone modifier, F1–F24, Insert, Pause, Scroll Lock, or any key combined with Ctrl or Alt.
  - `updateDictation` always uses `DesktopOverlay::globalShortcutDown`, in Live and in Studio, focused or not. `main.cpp` calls it every loop with `blocked` true only while a shortcut is being recorded in Settings. Typing in a Studio text field does not block it.
  - `ReservedHotkey` uses `RegisterHotKey(nullptr, ...)` with `MOD_NOREPEAT` and follows keyboard layout changes as `updatePeekHotkey` does. Lone modifiers are not registered. If registering fails, dictation still works.
  - Save and load `dictation.cfg` beside `system-audio.cfg`. An invalid or conflicting shortcut loads as none.
- [ ] **Step 4: Implement the settings.** In Microphone, a section after "Understanding you":
  - Section `Dictation`, description `Types what you say into the app you're using. She doesn't hear it.`
  - Shortcut row `Dictation shortcut`, optional (`voiceConflicts(3)`), and the same row under Shortcuts → `On your desktop`.
  - Segments `Shortcut mode`: Hold `Hold to talk. Your words are pasted when you let go.`; Toggle `Press once to start, again to paste.`
  - A rejected shortcut keeps the old one and reports `Use a function key, a single Ctrl, Shift or Alt, or a combination with Ctrl or Alt.`
  - Add the dictation shortcut to every other conflict list: `voiceConflicts`, the Studio shortcuts, Peek and Return to Studio.
- [ ] **Step 5: Implement the app side** in `main.cpp`.
  - Voice volume is 0 while `dictationQuiet(now)`. Her reply carries on silently and is not cancelled.
  - The level meter shows while `dictating()`, even when the microphone is muted for her.
- [ ] **Step 6:** Build and run `--live --smoke-test` and `--smoke-test`. Expected: exit code 0 for both.
- [ ] **Step 7:** Check by hand that Hold works with F8, Ctrl+Alt+D and Right Ctrl in Notepad, that no stray characters appear, and that release is noticed even though the key is reserved.
- [ ] **Step 8:** Commit `Add the dictation shortcut and settings`.

### Task 5: Tray menu and on-screen notices

**Files:** Modify `src/desktop_overlay.hpp`, `src/desktop_overlay.cpp`, `src/main.cpp`

**Interfaces**
- Consumes: `requestDictationCopy()`, `dictationAvailable` (Task 4); kind `notice` (Task 2).
- Produces:

```cpp
enum class Action { None, OpenStudio, Exit, CopyDictation };
void DesktopOverlay::showTray(const DesktopPresentation& presentation);  // stays until destruction
void DesktopOverlay::setDictationAvailable(bool available);
```

- [ ] **Step 1: Tray.** `showTray` is called once at startup, except in smoke tests. `close()` hides the overlay but keeps the icon. Tray messages and the taskbar-restart message are handled whether or not Live is active; mouse and Peek messages still only while it is.
- [ ] **Step 2: Menu.** `Open Studio`, `Copy last dictation` (greyed out until available), separator, `Exit compAInion`. The tooltip is `compAInion`, plus the Studio shortcut as today.
- [ ] **Step 3: Actions.** Handle them in both modes. In Studio, `Open Studio` restores and focuses the window, and the global Return to Studio shortcut stays Live only. `Exit` in Studio closes the window the normal way, so unsaved-change handling still runs. `CopyDictation` calls `requestDictationCopy()`.
- [ ] **Step 4: Notices.** `TranscriptOverlay` shows kind `notice` for 4 seconds, even when `enabled` is false. A later `clear` does not remove it; a new `live` text does.
- [ ] **Step 5:** Build and run both smoke tests. Expected: exit code 0.
- [ ] **Step 6:** Check by hand: one icon in Studio and in Live, none left after exit, copy works in both, greyed out before the first dictation, and the icon returns after restarting Explorer.
- [ ] **Step 7:** Commit `Add Copy last dictation to the tray menu`.

### Task 6: Documentation and full check

**Files:** Modify `README.md` (Voice chat, Live mode), `cissia-operating-prompt.txt`

- [ ] **Step 1:** Add a **Dictation** part under Voice chat: setting the shortcut, Hold and Toggle, clipboard behaviour, the tray item, and that text stays on the PC. Correct any text saying the tray icon is Live only. Add one line to the operating prompt so she can explain where the setting is.
- [ ] **Step 2:** Run the whole Python test set from Task 3 and both smoke tests.
- [ ] **Step 3:** With voice chat running, dictate into Notepad, a browser text box, Windows Terminal, an app running as administrator, and with the desktop in front. The last two must show a notice and leave the text on the clipboard. Repeat once while she is speaking, once in Always mode, and once with the microphone muted.
- [ ] **Step 4:** Commit `Document dictation`.
