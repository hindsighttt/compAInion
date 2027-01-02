# compAInion

compAInion is a real-time desktop companion. A toon-shaded 3D character renders in C++ and OpenGL. She listens through local speech-to-text, answers with DeepSeek, speaks with a Fish Audio voice and lip sync, and can act on your computer with your approval. You talk to her and change how she looks in **Studio**. **Live** puts her on your desktop as a transparent overlay.

- [Install from a release](#install-from-a-release)
- [Build and run on Windows](#build-and-run-on-windows)
- [Build and run on macOS](#build-and-run-on-macos)
- [API keys](#api-keys)
- [Troubleshooting](#troubleshooting)
- [Studio](#studio)
- [Live mode and Corner Peek](#live-mode-and-corner-peek)
- [Rendering](#rendering)
- [Animation, hair and cloth](#animation-hair-and-cloth)
- [Characters and personality](#characters-and-personality)
- [Voice chat](#voice-chat)
- [Companion capabilities](#companion-capabilities)
- [Desktop agent](#desktop-agent)
- [Phone app](#phone-app)
- [Speech-to-text tools](#speech-to-text-tools)
- [Lip sync](#lip-sync)
- [ZZZ Studio pose tools](#zzz-studio-pose-tools)
- [Avatar format](#avatar-format)
- [Project layout](#project-layout)

## Install from a release

You need Windows 10 or 11 (64-bit) with an OpenGL 3.3 graphics driver, a microphone, and an internet connection for the first launch.

1. Download `compAInion-Setup-<version>.exe` from the release and run it. It installs for your user only (no administrator prompt) and includes its own Python, Node.js and FFmpeg, so there is nothing else to install.
   Releases aren't signed yet, so a PC with Smart App Control turned on can block the installer or parts of the app. Windows has no way to allow a single app there.
2. Click **Install**, or **Options** first to pick the folder, a desktop shortcut and starting with Windows.
3. Start compAInion from the Start menu. The first time, a short setup checks that everything is there, asks for your DeepSeek and Fish Audio API keys if they are missing (see [API keys](#api-keys)), and introduces Koko, the character that comes with compAInion. Keep her as she is, or choose another model, name and personality. You also set your microphone, what she may do and where she sits. It downloads the Parakeet speech model (about 650 MB) while you carry on. **Finish later** opens Studio, and the setup continues from the same step the next time.

An installed copy updates itself. It looks for a new version on GitHub once a day, downloads it in the background and installs it the next time compAInion starts. To install it right away, click **Restart to update** at the top of Studio. Every download is checked against the SHA-256 that GitHub lists, and the request says nothing about you beyond what any web request does. Turn this off with **Settings → General → Update automatically**; **Settings → About** can still check by hand. Copies built from source don't check, so update them with Git. Version 0.9.2 and older can't update themselves yet.

To update by hand, run the newer installer: your characters, settings, keys and own files stay as they are, and if anything goes wrong the old version is put back. Running the same version again offers a repair. Uninstall from Windows' **Settings → Apps**, where you can also choose to delete your data.

For scripts, `compAInion-Setup-<version>.exe --silent` installs or updates without a window. Add `--folder <path>`, `--desktop-shortcut`, `--start-with-windows` or `--close-app` as needed. It exits with 0 when done, 1 on an error, 2 when compAInion is open, 3 without enough space, 4 when the download is damaged and 5 when it can't be installed there. The app itself uses `--update --folder <path>`, which updates that copy without questions and opens it again (`--startup` opens it in Live). `Uninstall.exe --silent` in the install folder removes it again, with `--delete-data` also your data.

Licenses for everything bundled are in the `licenses` folder of the install and in `licenses/THIRD-PARTY-NOTICES.md`.

Running from a source checkout instead? Install [Python 3.10+](https://www.python.org/downloads/windows/) (tick **Add python.exe to PATH**) and [Node.js 20+ LTS](https://nodejs.org), double-click **Setup.cmd** once (it installs speech-to-text, asks for the keys and offers a shortcut), then run `build\Release\compAInion.exe`. To build the installer yourself, run `.\tools\package.ps1 -Version <the version in CMakeLists.txt>` (needs Visual Studio C++ tools and Python with Jinja2). The installer itself is in `src/setup`, and `python tools/test_setup.py` tests it in a sandbox. From `models\` it bundles only the model named in `tools/default-character.json`, so other models in that folder stay on your PC.

No console window appears. Talk to her with your push-to-talk key (**V** by default, set under **Settings → Shortcuts**), or set **Settings → Microphone → When to listen** to **Always**. Click **Go Live** in the top bar to put her on your desktop, and press **Ctrl+Shift+F4** to come back.

To open Studio without voice chat (no setup needed), run `build\Release\compAInion.exe --viewer-only`.

## Build and run on Windows

Requirements:
- CMake 3.24 or newer.
- Visual Studio with the **Desktop development with C++** workload.
- Python 3 with Jinja2.
- An OpenGL 3.3 graphics driver.
- Voice chat also needs Node.js 20+.

CMake fetches its versioned dependencies on the first configure: GLFW, Dear ImGui (docking), glad, glm, cgltf, stb, miniaudio and HeadAudio.

From a Visual Studio Developer PowerShell at the project root:

```powershell
python -m pip install Jinja2
cmake -S . -B build
cmake --build build --config Release --parallel
```

Koko's model and the two looks aren't in the repository. Without them everything still builds, and Studio opens with the Cesium Man sample. Voice chat uses Koko's personality in `tools/default-personality.txt` and the instructions in `tools/default-operating-prompt.txt`. To write your own, copy them to the project folder as `cissia-system-prompt.txt` and `cissia-operating-prompt.txt`.

Run all tests with `python tools/run_tests.py`. Add a name to run only some, such as `python tools/run_tests.py dictation`, or `--setup` to test the installer too. `updates` tests automatic updates with a server on this computer in GitHub's place, and `account` tests connecting to an account the same way.

| Command | What it does |
| --- | --- |
| `.\build\Release\compAInion.exe` | Opens the last-used character in Studio with voice chat |
| `.\build\Release\compAInion.exe --viewer-only` | Opens Studio without starting voice chat |
| `.\build\Release\compAInion.exe --first-start` | Tries the first setup in a temporary folder. Your characters, keys and settings stay as they are. Add `account` to see the planned steps with a compAInion account, which connect to nothing yet |
| `.\build\Release\compAInion.exe "C:\path\to\avatar.glb"` | Opens a specific model |
| `.\build\Release\compAInion.exe --live` | Starts directly in Live mode |
| `.\build\Release\compAInion.exe --startup` | Starts voice chat in Live with no console window (used by **Start with Windows**) |
| `.\build\Release\compAInion.exe --smoke-test` | Checks rendering, animation and the Studio layout in a hidden window |
| `--capture script.txt folder` | Runs a script of clicks and keys in a hidden window and saves pictures, for checking the interface (`src/ui/capture.cpp` lists the steps) |
| `--settings preset.cfg` | Loads and saves a named render preset |
| `--shader-dir folder` | Loads shaders from another folder |
| `--restore-character` | Reopens the last saved character |

Open a model with the Studio lighting preset:

```powershell
.\build\Release\compAInion.exe --settings .\models\cissia-studio-render.cfg .\models\Koko.glb
```

Use **Launch compAInion.cmd** to choose a character before opening Studio. With a single-config generator such as Ninja, set `-DCMAKE_BUILD_TYPE=Release` and look for the executable directly in `build`. Studio reopens the last character, or shows the bundled Cesium Man sample when there is none. Drop a `.glb` or `.gltf` file onto the window to load a different model.

## Build and run on macOS

There is no installer for the Mac yet, so it runs from a source checkout. You need:
- Apple's command line tools: `xcode-select --install`.
- CMake 3.24+, Python 3.10+ and Node.js 20+. With [Homebrew](https://brew.sh): `brew install cmake python node`.
- FFmpeg (`brew install ffmpeg`), only for voice notes from the phone app and for lip-syncing a file.

Double-click **Setup.command** once. It checks the list above and says what is missing, installs local speech-to-text (about 650 MB), builds the app, asks for your API keys and offers a desktop shortcut. It is safe to run again, for example after updating with Git. If macOS won't open it from Finder, run it in Terminal:

```bash
./Setup.command
```

Then open `build/Release/compAInion.app`, or use **Launch compAInion.command** to choose a character first. The commands for Windows above work the same, as `./build/Release/compAInion --viewer-only` and so on. Run the tests with `build/stt-venv/bin/python tools/run_tests.py`; what only exists on Windows is listed as skipped.

### Permissions

macOS asks for these, or you turn them on under **System Settings → Privacy & Security**. Restart compAInion after changing one.

| Permission | What needs it | Without it |
| --- | --- | --- |
| Microphone | Talking to her, and dictation | She hears silence |
| Accessibility | Typing dictated words into other apps, learning from your corrections, and clicking and typing for you | Dictated words are copied, and you press **Cmd+V** |
| Screen & System Audio Recording | Looking at your screen, listening to computer audio, and lowering other apps' volume | Those features don't work |

### Differences from Windows

- **Cmd+V** pastes, and the tray icon is in the menu bar.
- Your characters and settings are in `~/Library/Application Support/WaifuAI`. Paths such as `build\voice-chat` below are `build/voice-chat` here.
- **Cmd+W** closes the window that asks for approval, which counts as No. The Dock icon bounces where the taskbar button would flash.
- Lowering other apps' volume needs macOS 14.2 or newer.
- Computer audio leaves out compAInion's own sound.
- Speech recognition always runs on the processor, also with **Use graphics card**.
- Dictated words are never typed into password fields. They are copied instead.
- There is no installer and there are no automatic updates. Update with Git, then run **Setup.command** again.

## API keys

Voice chat uses two services: DeepSeek for replies and Fish Audio for her voice. Get keys at [platform.deepseek.com](https://platform.deepseek.com/api_keys) and [fish.audio](https://fish.audio/app/api-keys/). Keys are never stored in the repository. **Setup.cmd** (**Setup.command** on a Mac) asks for them and saves them for you, or you can provide them yourself in any of three ways.

1. **Environment variables:** set `DEEPSEEK_API_KEY` and `FISH_API_KEY`.
2. **Settings → API keys** in Studio. Restart compAInion after changing the DeepSeek or Fish Audio key.
3. **Local key files:** put one key per file in `build\voice-chat\deepseek.key` and `build\voice-chat\fish.key`. Settings writes these same files.

```powershell
New-Item -ItemType Directory -Force build\voice-chat | Out-Null
Set-Content build\voice-chat\deepseek.key 'your-deepseek-key'
Set-Content build\voice-chat\fish.key 'your-fish-audio-key'
```

Git ignores `build/` and every `*.key`, `.env`, `*secret*` and `*token*` file, so none of these can be committed by accident. Environment variables take priority over the files. Delegated coding agents never receive these keys, and her file and clipboard tools redact known API keys from what they return.

## Troubleshooting

| Problem | Fix |
| --- | --- |
| "Voice chat isn't set up yet" | Run **Setup.cmd** (**Setup.command** on a Mac) in the compAInion folder |
| "The voice session stopped with an error" | The dialog shows the end of `build\voice-chat\session.log`, which holds the voice session's full output. Missing keys, a missing Node.js, or no microphone are the usual causes |
| She doesn't answer | Watch the status under her name in **Talk**: it should go Recording → Transcribing → Waiting for DeepSeek → Speaking. If it returns to waiting right after transcribing, check `session.log` for an error from DeepSeek or Fish Audio, such as a wrong key or no credit |
| Studio opens but she can't talk | Your DeepSeek or Fish Audio key is missing. Add both under **Settings → API keys**, then start compAInion again |
| Nothing is heard while you talk | Pick the right **Input** under **Settings → Microphone**, and check that the microphone isn't muted |
| No window, or a graphics error | Update your graphics driver; compAInion needs OpenGL 3.3 |

Your characters and settings are stored in `%LOCALAPPDATA%\WaifuAI` (the folder keeps its original name so existing setups carry over). Delete that folder to start fresh.

## Studio

Studio shows her in the middle of the window, with panels for whatever you are changing. It is built with Dear ImGui.

### Workspaces

Switch with the tabs at the top.

| Workspace | What it's for |
| --- | --- |
| **Talk** | The conversation: what you both said, what she is doing right now, and a box to type to her. Click the microphone or hold your talk key to speak. The square button stops her mid-reply |
| **Look** | **Light**, **Style** and **Render** settings, with ready-made looks at the top and buttons for each render pass |
| **Motion** | Every animation with its length, a timeline, her idle and thinking animations, transitions, and hair and cloth physics |
| **Character** | Switch characters, add one with **+**, and edit the open one's **Personality**, **Voice** and **Abilities** |
| **Desktop** | How she appears in Live mode, with a live preview |

The bin in **Talk** clears the messages you see. She still remembers them for the rest of the session. The list is kept in `build\voice-chat\conversation.txt` while voice chat runs and removed when it closes.

### Top bar

- The logo opens the main menu: save or reload the look, save a new character, show or hide panels, the performance overlay and the timeline, reset the layout, and quit.
- Next to it, the character switcher changes or saves characters.
- The magnifier searches everything: workspaces, settings, animations, characters and actions.
- The gear opens **Settings**, and **Go Live** sends her to the desktop.

### Moving the camera

| Input | Action |
| --- | --- |
| Left drag | Orbit |
| Right drag | Pan |
| Scroll | Zoom |
| **Frame her** or **R** | Show all of her again |

Drag a slider to change it, click its number to type a value, or double-click it to reset it. Click a card's title to fold it away. A switch in a card's title turns the whole feature on or off.

### Settings

Open **Settings** with the gear in the top bar or **Ctrl+,**. It holds everything that applies to the whole app, and changes save immediately. Every character shares these settings, except the voice ID, speaking speed, thinking pose and transitions, which are saved for the character you have open. The desktop look can be either: turn on **Desktop → Same look for every character** to share it. Type in the search box to find a setting on any page.

| Page | Contents |
| --- | --- |
| **General** | Start with Windows, message box, timeline, performance overlay, VSync, backdrop, layout reset |
| **Account** | Connect this PC to your compAInion account, see your plan and what is left of the month, and sign out. Only paid accounts can connect: the Free plan needs the version from [compainion.cc](https://compainion.cc). She still talks with your own API keys |
| **Appearance** | Theme and colors |
| **Shortcuts** | Every Studio, desktop and voice shortcut |
| **Microphone** | Input device, live level meter, mute, live transcript, listening mode, speech model, dictation, computer audio |
| **Voice** | Volume, Fish Audio model, quality, speed and voice ID, lowering other apps, reply timing |
| **API keys** | Add, replace or remove the DeepSeek, Fish Audio, Tavily and Brave Search keys |
| **Behavior** | Emotions, animations, gestures and transitions |
| **Permissions** | Screen, clipboard, approvals, whole-computer files and background apps |
| **Connections** | Phone app, MCP servers and scheduled tasks |
| **Desktop** | How she appears in Live mode |
| **About** | Version, project page, graphics information, frame time, and shader status and reload |

### Default Studio shortcuts

| Key | Action |
| --- | --- |
| F1 | Show or hide the panels |
| F2 | Show or hide the performance overlay |
| F3 | Show or hide the timeline |
| F5 | Reload render settings and shaders |
| R | Frame model |
| Space | Pause or resume animation |
| Tab | Next animation |
| Esc | Quit, after asking |

Change any of these under **Settings → Shortcuts**. Click a shortcut and press the new key or combination. Tap and release a modifier to use it alone. Duplicates and unusable keys are rejected. Changes are saved right away.

## Live mode and Corner Peek

**Go Live** hides Studio and places her in a transparent, click-through overlay above ordinary windows, on the display that holds Studio. The current animation, render settings and voice session carry over. Live runs at up to 30 FPS. Right-drag on her to turn her, and double-click to reset the view.

Press **Ctrl+Shift+F4** to return to Studio. The compAInion icon in the notification area is there in Studio and in Live: click it to open Studio, or right-click it for **Open Studio**, **Copy last dictation** and **Exit compAInion**.

In the **Desktop** workspace:

- **Live mode** chooses between her **Full figure**, a **Corner Peek** portrait and a **Card**, with the screen corner and size.
- **Corner Peek** shows her as a portrait in a screen corner instead of always on screen:
  - **Portrait** sets zoom and crop, height and bottom fade, and **Gradient** its size, colors, opacity, softness and falloff.
  - She shows automatically while she prepares or speaks a reply. She hides while a coding agent works, and returns when she reads its report.
- **Card** shows her in a framed card, always on top or only when called. **Card frame** sets its corners, frame, outline, shadow and opacity.
- **Calling her** sets how the shortcut works. **Press to toggle**: each press shows or hides her. **Hold shortcut**: she shows while held. **Hold and hover**: you must also hold the pointer in the corner. The default shortcut is **Ctrl+Shift+F8**. She can also listen while she is shown: showing her starts recording, and hiding her sends what you said. Microphone mute still applies.
- **Thought bubble** shows short progress messages while she thinks. Match the microphone overlay or choose your own typeface, size, spacing, dots, opacity and colors. Drag the bubble in the preview, or use the offsets, to place it.
- **Save** keeps your changes and **Revert** drops them.

**Settings → General → Start with Windows** launches compAInion in Live when you sign in.

Each character stores its own desktop mode, sizes, corner, framing, colors and bubble style in `corner-peek.cfg`. **Settings → Desktop → Same look for every character** shares the mode, sizes, corner and thought bubble switch instead, and turning it off brings back each character's own. The peek shortcut, activation and listening option are always shared, in `%LOCALAPPDATA%\WaifuAI\desktop.cfg`.

## Rendering

Changes in **Look** apply immediately. **Save** writes `render.cfg` beside the executable, or the active character's settings. **Revert** reads them back, and the **Default** look restores the built-in values. A preset file only needs the keys it overrides. Colors are linear RGB and light directions point from the model toward the light.

| Section | Controls |
| --- | --- |
| Lighting | Master switch, toon bands, softness and diffuse, shadow tint, sky and ground ambient, key and fill direction, color and intensity, specular, exposure, tone mapping, background |
| Toon Style | Studio toon mode, face shadow map, toon map and matcap strength, palette strength, midpoint, shadow band and softness, toon highlights, outline width, color and tint, rim light color, strength, power and depth sampling |
| Ambient Occlusion | Samples, resolution scale, radius, bias, strength, power, blur radius, depth and normal sharpness |
| Shadows | Map resolution (128 to 8192), strength, bias and slope bias, filter radius and spacing, padding, alpha-blended casters |
| Anti-Aliasing | MSAA off, 2×, 4×, 8× or 16× (GPU permitting), plus FXAA contrast, threshold, strength and span |
| Floor | Shadow-only mode, contact and cast shadow strength, color, radius, offset, fade, roughness |

The **Web toon** and **Studio toon** looks each replace the whole look and keep your VSync choice. Switch off **Toon shading** for glTF metallic-roughness lighting, or click **Lights on** for flat base color. The renderer supports base color, metallic-roughness, normal maps, baked occlusion, matcaps and morph targets.

### Live shader editing

Edit and save the GLSL files in `shaders/` while compAInion runs. Start with `lighting.frag` for materials and toon shading, `outline.frag` for outlines, or `composite.frag` for tone mapping. Saved changes apply within about half a second, with all passes switched together after they compile. If compiling fails, the last working set stays active and **Settings → About** shows the error. **Reload shaders** there retries straight away and **F5** reloads shaders and settings together. If the shader folder can't load at startup, the viewer uses the copies built into the executable.

### Toon data textures

A GLB can embed normal maps, packed shading data and matcaps:
- `WaifuAI toon data v2/<material>` in the occlusion slot stores baked occlusion in red, toon ramp bias in green and matcap coverage in blue. Alpha holds the palette row times four plus the matcap slot.
- `WaifuAI toon data v3/<material>` uses the same channels, with alpha holding the palette row times eight plus the slot.
- `WaifuAI toon palette v1` holds the shallow and deep shadow colors.
- `WaifuAI matcap atlas v1` holds three square matcaps side by side.

## Animation, hair and cloth

The **Motion** workspace controls:
- **What she plays:** her idle and thinking animations.
- **While she talks:** switch to a thinking pose while she prepares an answer. **Finish the current loop first** finishes the current loop before blending. **Transition** is **Softer** (1.0 s in, 0.85 s out) or **Smooth** (0.65 s in, 0.55 s out). **Transition motion** sets the small head and upper-body corrections (default 55%).
- **Timeline:** play, pause, step a frame, jump to either end, loop, type a frame, or drag along the ruler.

**Cloth & hair physics** adds spring-bone motion to rigs that follow the ZZZ naming convention. Hair, skirt, tail and accessory bones trail behind the animated pose, bounce off capsule colliders built from the body skeleton, and stay inside a bend limit. Each group has its own stiffness, drag and max bend, and the colliders have an on/off switch and a scale. The animated pose is the rest target, so a still character settles exactly onto the clip. Clips that already key these bones keep their motion, and the simulation adds on top of it.

Rigs without cloth bones use a simpler head-driven hair spring with frequency, damping and max bend, and a head sway test.

The camera follows root motion in clips such as Run Start, and loose props stay out of the framing.

## Characters and personality

A character stores the model path, the clip selections, the render settings, her voice ID and speaking speed, the thinking pose and transitions, the desktop look and a personality prompt. Everything else in **Settings** is shared by all characters. Characters live in `%LOCALAPPDATA%\WaifuAI\characters`, and the voice launcher reopens the last one used.

To add one, press **+** after the last character in the **Character** workspace and choose a GLB, glTF or VRM model. The rest is optional: without a name she is called after the file, without a voice ID she speaks with Koko's voice, and without a personality she starts out warm. She starts with the look on screen. Her model stays where it is, so keep the file there.

To try a model first, and make it a character later:

1. Drop a GLB or glTF into Studio and adjust its look, animations and voice.
2. Choose **Save as new character** from the character switcher and enter a name. She starts with the personality on screen.
3. Use **Save look** to update it later. Switch characters from the top bar or the **Character** workspace. Studio draws each character's picture from her model and look, and redraws it when either changes.

To share a character or take her to another computer, choose **Export** in the **Character** workspace. It writes one `.companion` file with her model and animations, personality, look, desktop look, and voice ID and speaking speed. Your API keys, shortcuts, volume, permissions and folders stay out of it. Drop the file on Studio to see who is in it and add her. She gets her own copy of the model in the characters folder, and a number behind her name if it is taken. The file is an ordinary zip, but it has to stay as the app wrote it. A model with parts in separate files can't be exported: save it as a GLB first.

Edit the personality in **Character → Personality**. It can be up to 16 KiB and takes effect on her next reply. **Discard** drops unsaved edits. Use `--system-prompt path\to\prompt.txt` to override it for one session.

`cissia-operating-prompt.txt` holds compAInion's own instructions, added after the personality on every turn: speaking for text-to-speech, reply length, tools, web search, coding agents, emotion tags, animations, interruptions and agent reports. It is split into `[section]` blocks that are included only when they apply, for example `[emotions]` only while Emotions is on. Placeholders such as `{workspace}` and `{name}` are filled in, and lines starting with `#` are comments. It can be up to 64 KiB. If a save leaves either file unreadable, the session keeps the last valid version.

Koko is compAInion's own character. Her default personality is `tools/default-personality.txt`.

## Voice chat

Run the viewer with no arguments, or start the launcher directly:

```powershell
.\build\stt-venv\Scripts\python.exe .\tools\voice_chat.py
```

The pipeline:
1. She transcribes speech locally. Parakeet v3 is the default. To use Fluid Speech Pro, select it under **Settings → Microphone → Speech model** and restart compAInion. The first launch with Pro downloads about 800 MB. With Pro, **Settings → Microphone → Use graphics card** makes her understand you, and Dictation paste your words, much sooner. It is off by default, needs a restart and about 1.3 GB of graphics memory, and works with DirectX 12 cards. If the card can't be used, the processor takes over and a message says so. No microphone audio leaves your computer. [Fluid Speech Pro model card](https://huggingface.co/FluidVoice-Labs/fluid-speech-pro-onnx)
2. DeepSeek receives the transcript and recent turns.
3. Fish Audio speaks the reply while lip sync animates her mouth.

The microphone pauses while she talks. Close the viewer or press Ctrl+C to end the session.

| Option | Effect |
| --- | --- |
| `--live` | Start in Live mode |
| `--text "Hello"` | Send one typed message instead of using the microphone |
| `--engine parakeet\|fluid-speech-pro\|whisper\|whisper-base\|zipformer` | Override the recognizer selected in Studio |
| `--device N` | Choose the microphone |
| `--choose-character` | Pick a saved character first |
| `--workspace folder` | Folder her tools work in (default: this project) |
| `--chat-only` | Disable desktop tools |
| `--permission-mode ask\|automatic` | Set desktop approvals (remembered) |
| `--agents-status` | List detected coding CLIs |

**Settings → Voice**
- **Voice model** and **Quality:** High, Balanced or Fast trade quality against latency. Paid models use Fish Audio Developer API credits, and **S2.1 Pro (Free)** costs nothing.
- **Speaking speed:** 0.5× to 2.0×.
- **Voice ID:** paste a 32-character Fish Audio voice ID, or use **Use Koko's voice** (`1766e5d5022a4ff294ff4840f960c9e9`).
- **Playback:** volume, mute, a mute shortcut, reply delay, and whether to wait for the whole reply. Waiting is on by default: she starts once she has all the audio, so there are no gaps.

**Settings → Microphone**
- Input device, mute, and an optional on-screen microphone level overlay.
- **Show what I'm saying** puts your words on screen while you talk. It is off by default and applies at once. The words are a preview and may change; she answers the final transcription. With Fluid Speech Pro, Parakeet makes the preview and is downloaded if missing, unless **Use graphics card** is on: then Pro makes it too.
- **When to listen:** **Always** listens after each pause. **Hold** records while you hold the push-to-talk key. **Toggle** starts and stops recording with each press. Hold and Toggle also let you interrupt her mid-sentence.
- Recordings have no length limit. Long speech is decoded in pieces at its quietest moments, and in Always mode it is sent only once you actually pause.

Settings are saved in `build/voice-chat/controls.cfg` and apply to the next reply. The status under her name in **Talk** shows the live voice state: listening, recording, transcribing, waiting for DeepSeek, generating audio or speaking.

### Dictation

Press a shortcut in any app, talk, and your words are pasted into the app in front. It works in Live and in Studio, uses the speech model you already chose, and never presses Enter. Voice chat must be running and finished loading.

No shortcut is set at first, so dictation is off. Set **Dictation shortcut** under **Settings → Microphone → Dictation** (it is also listed under **Settings → Shortcuts**). It can be:
- A function key (F1 to F24), Insert, Pause or Scroll Lock.
- A single Ctrl, Shift or Alt, on either side. Right Alt doesn't work alone on keyboard layouts where it is AltGr.
- Another key together with Ctrl or Alt.

**Ctrl+V** can't be used, because it is what pastes your words, and neither can a shortcut compAInion already uses. With a single Ctrl, Shift or Alt, a press that is joined by another key or a mouse button, such as Right Ctrl+C, is left to that shortcut and doesn't dictate. In Hold mode, another key or a click partway through also drops the recording.

**Shortcut mode** is one of these (Hold is the default):
- **Hold:** talk while you hold the shortcut, and let go to paste. Presses shorter than 0.3 seconds are ignored.
- **Toggle:** press once to start, again to paste.

In a long dictation, each part is transcribed when you pause, so there is little left to wait for at the end. If you let go of the shortcut while you are still saying a word, recording goes on until you finish it, for at most 0.6 seconds.

While you dictate, she doesn't hear you, whatever her listening mode, and it works with her microphone muted. She goes silent: a reply already under way carries on without sound.

**Your clipboard.** Pasting puts your words on the clipboard and sends Ctrl+V. Half a second later, what you had copied before is put back, unless you copied something else in the meantime, or it held more than 64 MB or something that can't be saved. Pasted dictations are marked to stay out of Windows clipboard history and cloud sync.

If the desktop or taskbar is in front, the words can't be pasted. A message on screen says so, and your words stay on the clipboard for you to paste with Ctrl+V. compAInion can't paste into an app running as administrator, and the shortcut may not respond while one is in front. If a message says **Couldn't paste. Right-click the tray icon to copy your words.**, or your words went somewhere without a text box, right-click the tray icon and choose **Copy last dictation**. It is greyed out until there is one, and only the latest is kept, until voice chat closes. Opening the tray menu cancels a dictation in progress.

**Your own words.** Under **Settings → Microphone → Dictation words**, list words it hears wrongly and how you write them, such as "Versal" and "Vercel" or "cube cuttle" and "kubectl". They are fixed in every dictation before it is pasted. Only whole words are replaced, and capital letters in what was heard don't matter.

**Learn from my corrections** (off by default) finds such words for you. After pasting, it watches that one text box for up to 30 seconds, until you leave it or dictate again. If you make the same correction twice within a week, a small question asks whether to always use your spelling. Nothing is added unless you choose **Yes**, and after **No** it doesn't ask about that correction again. It looks for misheard words and names, not for rewording, and ignores common words such as "there". It never reads password boxes. It works in apps that let Windows read their text, such as Edge and ordinary Windows text boxes; VS Code's editor doesn't unless its screen reader mode is on. For other apps, add the words by hand.

**Privacy.** The audio and text stay on your PC: they are not sent to her, DeepSeek or Fish Audio, and are not logged. With **Show what I'm saying** on, the words also pass through a local preview file, `build\voice-chat\live-transcript.txt`. With **Learn from my corrections** on, the text box is read in memory only; just the corrected pairs of words are saved, in `dictation-words.txt`, `dictation-declined.txt`, `dictation-corrections.json` and `dictation-question.txt` in the same folder. One exception: **Copy last dictation** is an ordinary copy, so Windows clipboard history, and its cloud sync if you turned that on, can keep those words. Words left on the clipboard or on screen can still be seen by her if you let her read the clipboard or screen.

## Companion capabilities

Under **Character → Abilities**, and in **Settings** under **Behavior**, **Permissions** and **Voice**:

| Setting | Effect |
| --- | --- |
| **Emotions** | Her voice carries emotion and her face shows it while she talks |
| **Choose her own animations** | She can sit, sleep, react and so on by choosing her own clip |
| **Gestures while speaking** | A tag such as `[surprised]` or `[shy]` plays a matching gesture when her voice reaches it, at least 2.5 s apart. Needs the two settings above |
| **Hold gestures until she finishes** | A gesture loops until she stops talking or picks another |
| **Lower other apps while speaking** | Other apps get quieter while she talks (**Lower by** 0 to 100%) and are restored about 0.7 s later. Original volumes are saved so a crash can't leave apps quiet |
| **See your screen** | When asked, she can check the cursor and open windows, and look at the screen or one window. DeepSeek describes the screenshot separately, and the image is deleted right away. Ask specifically about compAInion Studio to include it. The Live overlay stays out of screenshots |
| **Read your clipboard** | When asked, she can read copied text (about 12,000 characters, with keys redacted), have a copied image described, or list copied files |

All are off by default except Emotions.

With **See your screen** on, ask “Where’s the address bar on my screen?” or “Where’s the Go Live button in your Studio?” She marks the visible item with a glowing white outline that expands and contracts for about five seconds. You can click through the outline and keep using the app normally. If Studio is closed or minimized, open or restore it before asking about its controls.

## Desktop agent

With tools enabled, she can work in her workspace folder:
- List, find, read and search files.
- Keep a task plan.
- Create and edit text files.
- Run PowerShell commands such as builds and tests.
- Open files and apps.

By default, file edits show a diff for approval, and commands and launches ask first, in Studio and in Live. She asks in a small window next to her: click the button to allow it, or press Esc in it to say no. It never takes the keyboard by itself. Under **Settings → Permissions**:
- **Approvals:** **Ask first** or **Automatic**. This is remembered in `build/voice-chat/desktop-permissions.txt`.
- **Files on the whole computer:** lets her file tools accept paths anywhere on the computer, not just the workspace. Approvals still apply and coding agents stay in the workspace.
- **Use apps in the background** lets her work in the app windows you’ve added under **Allowed apps**. Turn on **Allow every app** to include any supported app you open. Turn it off to use your saved list again. Your approval setting still applies.

Credential files are excluded from her file tools. Every action is logged to `build/voice-chat/desktop-actions.jsonl`.

### MCP servers

Turn on **Settings → Connections → Use MCP servers** to give her tools from [MCP](https://modelcontextprotocol.io) servers listed in `%LOCALAPPDATA%\WaifuAI\mcp.json` (override the path with `WAIFU_MCP_CONFIG`):

```json
{ "mcpServers": { "files": { "command": "npx", "args": ["-y", "@modelcontextprotocol/server-filesystem", "C:\\Users\\me\\Documents"] } } }
```

Studio lists each server with its state and tool count, and a choice of **Off**, **Ask first** or **Automatic**. **Ask first** always asks, even when **Approvals** is set to **Automatic**. **Open file** edits the list. Local stdio servers are supported, but remote servers, resources and prompts are not. She can add or remove servers when you ask, and always shows the full command and waits for your approval. Servers never receive your API keys for DeepSeek, Fish Audio or web search. If one needs a key, give it in that server's `"env"` in the list. Only add servers you trust. Run the tests with `node tools/test_mcp_client.mjs`.

### Claude Code, Codex and OpenCode

She can hand tasks to installed coding CLIs, read their reports and continue their sessions:
- "Ask Claude Code to review the shader loader and report its top findings."
- "Give Codex the failing test and have it report what it changed."
- "Continue the latest Codex run and ask it to verify the remaining test."
- "Stop Claude, it's going the wrong way, and tell it to only touch the tests." While a run is working she can interrupt it, send it a follow-up, or queue a follow-up for when it finishes. The CLIs take no new input mid-turn in headless mode, so a follow-up stops the run and resumes its session with your message.

**Review** mode uses each CLI's review permissions, and **Work** mode allows edits and commands. Reports are saved in `build/voice-chat/agent-runs/` and survive restarts. Closing the viewer cancels a running agent.

## Phone app

The compAInion mobile app (a separate repository, built for Expo Go) shows the live character full screen on your phone, plays her voice with lip sync, lets you type or send voice notes, and lets you approve her desktop actions remotely. The PC side is `tools/remote_bridge.py`, which runs inside voice chat and is off by default.

```powershell
python tools\remote_bridge.py --enable
```

This turns it on, creates a pairing token in `build\voice-chat\remote.key`, and prints the addresses to type into the app. Restart voice chat to apply it, and allow `python.exe` on private networks when Windows Firewall asks. `--disable` turns it off, and `--new-token` unpairs every phone. You can also pass `--remote` to `voice_chat.py` for one session.

- **She is drawn on the phone, not streamed as video.** The app's full-screen stage is a page the bridge serves at `/stage` (`tools/remote_stage`): WebGL 2 ports of `src/renderer.cpp` and the model loader, running this PC's own shaders from `shaders/` (converted to GLSL ES as they load). The phone downloads her GLB once and keeps it. The viewer (`src/remote_view.cpp`) sends a scene manifest (what `src/avatar.cpp` decided about the model: draw order, material flags, bounds) and the render settings, then her pose 20 times a second (10 with the app's data saver): about 6 KB each, roughly 120 KB/s. The phone interpolates between poses and applies the mouth shapes itself, in step with the voice it plays.
- **When you change `src/renderer.cpp`, `src/avatar.cpp` or the shader uniforms, update `tools/remote_stage/stage.js` to match.** Shader edits that keep the same uniforms reach the phone without changes. To check that the phone still matches the PC, open `http://localhost:8765/stage#token=<token>&debug=1` in a desktop browser and run `await __snapshot({framing: 'full'})` in its console: the PC renders the same pose, and the page shows both pictures side by side with their difference and returns how far apart they are.
- Questions from the phone are answered on the phone only: the PC still moves her mouth, but plays silence.
- Phone messages wait until she is idle, like scheduled tasks, so they never talk over you at the PC.
- Approvals appear on the phone and the PC at the same time, and the first answer wins.
- Voice notes are decoded with FFmpeg and transcribed by a second copy of the speech model, loaded on the first voice note.
- Use it on your own network or over Tailscale. Never forward the port to the internet: anyone with the token can ask her to act on your PC. A tunnel such as ngrok works for testing, but free plans have small monthly data allowances, and the first visit downloads her whole model (about 57 MB for Cissia).

Run the tests with `python tools\test_remote_bridge.py`.

## Speech-to-text tools

Install the runtime and models under `build`:

```powershell
.\tools\setup_speech_to_text.ps1
```

Add `-Engine parakeet`, `whisper`, `whisper-base` or `zipformer` to download only one model. To try a recognizer on its own:

```powershell
$stt = '.\build\stt-venv\Scripts\python.exe'
& $stt .\tools\speech_to_text.py --mic --engine parakeet
& $stt .\tools\speech_to_text.py --file 'C:\path\to\speech.wav' --reference 'C:\path\to\transcript.txt'
```

- **Recognizers:** Parakeet TDT v3, Whisper large-v3-turbo and Whisper Base give a transcript after each utterance. The English Zipformer also streams partial results.
- **Comparing files:** `--file` needs FFmpeg on your PATH and reports decode time, and `--reference` adds a word error rate.
- **Other options:** `--devices` lists microphones and `--json` emits JSON lines. `--whisper-device cuda` needs CUDA and cuDNN.

## Lip sync

She has five speech morphs. The viewer classifies the audio with the bundled English HeadAudio model, maps vowels directly, approximates consonants, and blends those weights over the current clip.

To test Koko's voice and lip sync, build Release first, and make sure your Fish Audio key is set (see [API keys](#api-keys)):

```powershell
.\tools\test_cissia_voice.ps1          # free s2.1-pro-free model
.\tools\test_cissia_voice.ps1 -Pro     # s2.1-pro, uses Developer API credits
.\tools\test_gesture_demo.ps1          # gestures mid-speech demo
```

To lip-sync a speech file (needs Node.js 20+ and FFmpeg):

```powershell
node .\build\Release\play_lipsync.mjs "C:\path\to\speech.wav" --settings .\models\cissia-studio-render.cfg .\models\Koko.glb
```

Pass `--pcm` instead of a file to stream mono 16 kHz 16-bit PCM through stdin.

## ZZZ Studio pose tools

- **Exact export override:** `python .\tools\patch_zzz_exact_export.py --refresh` adds a **JSON** button to each clip in ZZZ Studio's Animations drawer. It works through Chrome DevTools Local Overrides in `build/zzz-chrome-overrides`. [Chrome Local Overrides](https://developer.chrome.com/docs/devtools/overrides)
- **Import an Exact export:** `python -B .\tools\import_cissia_exact.py .\models\Cissia-ZZZ.glb maker.json output.glb` converts full-rig samples, including the tail and facial weights, into a GLB. Add `--clip other.json` for more clips and `--hide-items` for clips that park props offscreen. Needs NumPy and SciPy.
- **Custom tail poses:**
  1. Save poses in ZZZ Studio's Pro Pose as `Tail @ <seconds>`.
  2. Run `tools/merge-zzz-tail-poses.js` in the DevTools console on your Animation Maker JSON.
  3. Apply the result with `python .\tools\apply_zzz_tail.py input.glb idle-tail.json output.glb`.

## Avatar format

Use **glTF 2.0 Binary (`.glb`)**. Separate `.gltf` files work too, with their buffers and images beside them. For best results:
- Triangle meshes.
- PNG or JPEG textures.
- Up to four joint influences per vertex.
- Clearly named actions.
- No mesh compression.

The viewer supports skeletal and node animation, morph targets, vertex colors, 32-bit indices, and opaque, alpha-masked and blended materials. [glTF 2.0 specification](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html)

## Project layout

| Path | Contents |
| --- | --- |
| `src/main.cpp` | Window, input, playback clock, Studio/Live switching |
| `src/launch.*`, `src/startup_entry.*` | Finding the folders, opening the voice session, and **Start with Windows** |
| `src/scene.*` | Camera, and drawing her for Studio, Live, Corner Peek and her headshot |
| `src/self_tests.*`, `tests/`, `tools/run_tests.py` | The checks behind `--smoke-test`, the physics tests, and one command for all tests |
| `src/avatar.*`, `src/cloth_physics.*` | Model import, animation, hair and cloth simulation |
| `tools/default-character.json` | The character the app comes with: name, voice, model file, animation prefix and looks. Configure and build after changing it |
| `src/known_models.hpp` | Mesh, material and animation names of the models with extras such as lip-sync |
| `src/renderer.*`, `shaders/` | OpenGL passes and live-editable GLSL |
| `src/render_settings*` | Render settings, presets and the field list the UI is built from |
| `src/tuning_panel.*` | Studio state and input handling |
| `src/voice_controls.*` | Voice settings, talk shortcuts and status, exchanged with the voice scripts through small files |
| `src/setup/` | The installer: the window (`window`, `mascot`, `main`), what it does to the PC (`engine`) and the packed files (`archive`, `pack`) |
| `src/ui/` | The Studio interface: drawing and animation (`kit`), controls (`widgets`), the window around her (`shell`, `stage`), one file per workspace, and settings |
| `src/background_load.*`, `src/window_frame.*` | Loading behind the opening animation, and the custom title bar |
| `tools/make_ui_assets.py` | Builds the interface fonts, icons and backdrop |
| `src/desktop_overlay.*`, `src/desktop_settings.cpp` | Live window, tray icon and shortcuts, and their settings file |
| `src/overlay_drawing.*`, `src/voice_overlays.cpp` | Corner Peek, card and thought bubble; the microphone overlay, live transcript and dictation question |
| `src/files.hpp`, `tools/common.py`, `tools/shared_files.mjs` | Helpers shared by the other files, such as replacing a file safely |
| `src/character_profile.*` | Character save and load |
| `tools/voice_chat.py`, `tools/speech_to_text.py` | Voice session and local recognizers |
| `tools/dictation_words.py`, `tools/correction_watch.py` | Dictation words: replacing them, and learning them from corrections |
| `tools/dictation.py`, `tools/speech_pauses.py`, `tools/paste_text.py`, `src/dictation_shortcut.hpp` | Dictation: recording and delivery, finding pauses, clipboard and paste, shortcut rules |
| `tools/play_lipsync.mjs` | The conversation, her speech and lip-sync streaming |
| `tools/providers.mjs`, `tools/account.py` | DeepSeek and Fish Audio through your own keys, or through an account in the website's version |
| `tools/desktop_agent.py`, `tools/mcp_client.mjs`, `tools/coding_delegates.py` | Desktop tools, MCP client, coding-agent delegation |
| `src/approval_prompt.*`, `tools/approvals.py` | The window that asks for approval, and the questions it shows |
| `assets/` | Cesium Man sample (CC BY 4.0, [source](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/CesiumMan)) and the interface fonts with their licenses |
