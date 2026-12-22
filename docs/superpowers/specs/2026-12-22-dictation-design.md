# Dictation

Status: approved 2026-12-22.

## Intent

Press a key in any app, talk, and the words are pasted there. compAInion already has the microphone, the speech
models and global shortcuts, so no separate dictation app (FluidVoice, Hex, VoiceClip) needs to be installed.

## Goals

- **Shortcut:** its own key, Hold or Toggle, working in every app, in Live mode and while Studio is open, focused or not.
  Unset by default, which means the feature is off.
- **Text:** the recognizer's exact words, from the speech model already selected. No extra download.
- **Paste:** goes into the app that is in front when the text is ready. Never presses Enter.
- **Her:** dictation is never sent to her, never appears in the chat or on the phone, and starts no reply. She goes
  quiet while the user dictates. This holds in every listening mode, including Always, and while the microphone is
  muted for her.
- **Tray:** right-click, **Copy last dictation**. Greyed out until there is one. The tray icon is also shown while Studio
  is open; today it exists only in Live mode.

## Paste rules

1. Save the current clipboard, then place the dictation on it, marked to stay out of Windows clipboard history and
   cloud sync.
2. Wait until Shift, Alt and Win are released (at most 2 seconds), then send Ctrl+V. Leave a Ctrl the user is holding alone.
3. After 500 ms, restore the saved clipboard, but only if nothing else changed the clipboard in the meantime.
4. A clipboard that cannot be saved does not block the paste. It is just not restored.
5. If the desktop or taskbar is in front, or Windows refuses the key press (an app running as administrator), leave the
   text on the clipboard and say so on screen.

## Recording rules

- Ignore a hold shorter than 300 ms.
- Keep recording briefly after release (200 ms) so the last word is not cut off.
- Show the existing level meter, and the live words when "Show what I'm saying" is on.
- No length limit, like push to talk.

## Constraints

- Studio UI stays on Dear ImGui.
- Dictated text is never written to disk, except the existing live-transcript file when that setting is on. The last
  dictation is kept in memory until compAInion closes.
- FluidVoice is GPL-3.0. Its code is not copied. Hex (MIT) and FluidVoice were read for behaviour only.

## Non-goals for this version

AI cleanup, history, statistics, translation, custom words, sound cues, and running without the DeepSeek and Fish
Audio keys.

## Approaches

1. **Inside the current speech engine (chosen).** Uses the model already in memory. The engine waits while she thinks and
   speaks, so dictation needs its own path beside the conversation.
2. **A separate background helper.** Simple to isolate, but loads the speech model a second time.

## Left to the builder

How the two processes exchange the text, thread layout, exact wording of messages, and where the setting sits in the
Microphone page.
