# Third-party notices

compAInion includes or downloads the software and data below. Each keeps its own license; the full license texts
for bundled runtimes and Python packages are in the `licenses` folder next to this file, and the headaudio and
font licenses are next to those files in the install folder.

## Bundled in the installer

| Component | License | Notes |
| --- | --- | --- |
| Python (embeddable distribution) | Python Software Foundation License | `licenses/python-LICENSE.txt` |
| Node.js | MIT (with bundled components under their own licenses) | `licenses/node-LICENSE` |
| FFmpeg (LGPL build, unmodified, from BtbN/FFmpeg-Builds) | LGPL 3 (built with --enable-version3, no GPL or nonfree parts) | See below |
| numpy, sounddevice, comtypes, cffi and their dependencies | BSD, MIT | `licenses/python-packages/` |
| sherpa-onnx (including its sherpa-onnx-core wheel) | Apache 2.0, (c) the k2-fsa authors, https://github.com/k2-fsa/sherpa-onnx | The core wheel ships no license file of its own; this entry is its notice |
| ONNX Runtime (inside the sherpa-onnx wheel, and the onnxruntime-directml wheel) | MIT, (c) Microsoft | https://github.com/microsoft/onnxruntime |
| DirectML (DirectML.dll, inside the onnxruntime-directml wheel) | Microsoft Software License Terms for DirectML | https://www.nuget.org/packages/Microsoft.AI.DirectML |
| GLFW | zlib | Linked into compAInion.exe |
| Dear ImGui | MIT | Linked into compAInion.exe and the installer |
| glad, glm, cgltf | MIT | Linked into compAInion.exe |
| stb (stb_image and friends) | Public domain or MIT | Linked into compAInion.exe |
| miniaudio | Public domain or MIT-0 | Linked into compAInion.exe |
| HeadAudio (lip sync) | MIT | `build/Release/headaudio/LICENSE` |
| Inter font | SIL Open Font License 1.1 | `build/Release/assets/fonts/Inter-LICENSE.txt` |
| Geist and Instrument Serif fonts (converted, with fewer characters) | SIL Open Font License 1.1 | `build/Release/assets/fonts/Geist-LICENSE.txt`, `InstrumentSerif-LICENSE.txt` |
| Lucide icons (as a font) | ISC, parts MIT | `build/Release/assets/fonts/Icons-LICENSE.txt` |
| Cesium Man sample model | CC BY 4.0 (Cesium, from the Khronos glTF samples) | `build/Release/assets/CesiumMan-LICENSE.md` |

### FFmpeg (LGPL)

compAInion runs the unmodified `ffmpeg.exe` as a separate program and does not link against it. You can replace
it with any compatible build by overwriting `runtime\ffmpeg.exe`. FFmpeg is a trademark of Fabrice Bellard.
Source code for the version bundled is available at https://ffmpeg.org/download.html, and the exact binary build
comes from https://github.com/BtbN/FFmpeg-Builds (the `lgpl` variant, which excludes GPL-only components).
The FFmpeg license text is in `licenses/ffmpeg-LICENSE.txt`.

## Downloaded on first run (not bundled)

| Component | License | Source |
| --- | --- | --- |
| NVIDIA Parakeet TDT 0.6B v3 speech recognition model (int8 ONNX export) | CC BY 4.0, (c) NVIDIA | https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3 via the sherpa-onnx model releases |
| Silero VAD | MIT | https://github.com/snakers4/silero-vad via the sherpa-onnx model releases |

## Online services you connect to with your own keys

DeepSeek (chat) and Fish Audio (voice) are used with API keys you provide. Their terms and pricing apply to your
account. Nothing from those services is bundled.
