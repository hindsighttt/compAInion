"""Capture what the computer plays as 16 kHz mono float32: WASAPI loopback on Windows, a Core Audio tap on macOS."""

import ctypes
from ctypes import POINTER, Structure, byref, c_byte, c_int, c_int64, c_uint32, c_uint64, c_ulong, c_ushort, c_void_p
from pathlib import Path
from queue import Empty, Full, Queue
import sys
from threading import Event, Thread
from time import monotonic

import numpy as np

RATE = 16000

_WAVE_FORMAT_PCM = 1
_WAVE_FORMAT_IEEE_FLOAT = 3
_WAVE_FORMAT_EXTENSIBLE = 0xFFFE

_CLSCTX_ALL = 0x17
_E_RENDER = 0
_E_CONSOLE = 0
_AUDCLNT_SHAREMODE_SHARED = 0
_AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000
_AUDCLNT_BUFFERFLAGS_SILENT = 0x2


class _Status:
    input_overflow = False


class _WAVEFORMATEX(Structure):
    _pack_ = 1
    _fields_ = [
        ("wFormatTag", c_ushort),
        ("nChannels", c_ushort),
        ("nSamplesPerSec", c_ulong),
        ("nAvgBytesPerSec", c_ulong),
        ("nBlockAlign", c_ushort),
        ("wBitsPerSample", c_ushort),
        ("cbSize", c_ushort),
    ]


class _GUIDRaw(Structure):
    _fields_ = [
        ("Data1", c_ulong),
        ("Data2", c_ushort),
        ("Data3", c_ushort),
        ("Data4", c_byte * 8),
    ]


class _WAVEFORMATEXTENSIBLE(Structure):
    _pack_ = 1
    _fields_ = [
        ("Format", _WAVEFORMATEX),
        ("wValidBitsPerSample", c_ushort),
        ("dwChannelMask", c_ulong),
        ("SubFormat", _GUIDRaw),
    ]


def _is_subformat_float(subformat):
    # KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = {00000003-0000-0010-8000-00aa00389b71}
    return subformat.Data1 == 3 and subformat.Data2 == 0 and subformat.Data3 == 0x10


def _is_subformat_pcm(subformat):
    # KSDATAFORMAT_SUBTYPE_PCM = {00000001-0000-0010-8000-00aa00389b71}
    return subformat.Data1 == 1 and subformat.Data2 == 0 and subformat.Data3 == 0x10


def decode_pcm(raw, frames, channels, bits_per_sample, is_float):
    """Convert raw interleaved PCM bytes into a 1-D mono float32 array in [-1, 1]."""
    if frames <= 0 or channels <= 0:
        return np.empty(0, dtype=np.float32)
    if is_float and bits_per_sample == 32:
        samples = np.frombuffer(raw, dtype="<f4", count=frames * channels)
    elif not is_float and bits_per_sample == 16:
        samples = np.frombuffer(raw, dtype="<i2", count=frames * channels).astype(np.float32) / 32768.0
    elif not is_float and bits_per_sample == 32:
        samples = np.frombuffer(raw, dtype="<i4", count=frames * channels).astype(np.float32) / 2147483648.0
    elif not is_float and bits_per_sample == 24:
        data = np.frombuffer(raw, dtype=np.uint8, count=frames * channels * 3).reshape(-1, 3)
        packed = np.empty((data.shape[0], 4), dtype=np.uint8)
        packed[:, 1:] = data
        packed[:, 0] = 0
        samples = (packed.view("<i4").reshape(-1) >> 8).astype(np.float32) / 8388608.0
    else:
        raise RuntimeError(f"Unsupported WASAPI mix format: float={is_float}, bits={bits_per_sample}")

    if channels == 1:
        return samples.astype(np.float32, copy=True)
    return samples.reshape(frames, channels).mean(axis=1, dtype=np.float32)


class LinearResampler:
    """Streaming mono float32 resampler from an arbitrary device rate to target rate."""

    def __init__(self, src_rate, dst_rate=RATE):
        if src_rate <= 0 or dst_rate <= 0:
            raise ValueError("Sample rates must be positive.")
        self.src_rate = int(src_rate)
        self.dst_rate = int(dst_rate)
        self._factor = self.src_rate // self.dst_rate if self.src_rate % self.dst_rate == 0 else 0
        self._carry = np.empty(0, dtype=np.float32)
        self._phase = 0.0
        self._step = self.src_rate / self.dst_rate

    def process(self, samples):
        if samples.size == 0:
            return np.empty(0, dtype=np.float32)
        if self.src_rate == self.dst_rate:
            return np.asarray(samples, dtype=np.float32)
        if self._factor > 1:
            combined = np.concatenate((self._carry, samples)) if self._carry.size else samples
            usable = (combined.size // self._factor) * self._factor
            self._carry = combined[usable:].copy()
            if usable == 0:
                return np.empty(0, dtype=np.float32)
            return combined[:usable].reshape(-1, self._factor).mean(axis=1, dtype=np.float32)

        # General fractional resampling via continuous linear interpolation.
        combined = np.concatenate((self._carry, samples)) if self._carry.size else samples
        if combined.size < 2:
            self._carry = combined.copy()
            return np.empty(0, dtype=np.float32)
        limit = combined.size - 1
        if self._phase >= limit:
            self._phase -= limit
            self._carry = combined[-1:].copy()
            return np.empty(0, dtype=np.float32)
        count = int((limit - self._phase) / self._step) + 1
        positions = self._phase + np.arange(count, dtype=np.float64) * self._step
        # Guard against floating-point overshoot on the final index.
        while positions.size and positions[-1] >= limit:
            positions = positions[:-1]
        if positions.size == 0:
            self._carry = combined.copy()
            return np.empty(0, dtype=np.float32)
        idx = positions.astype(np.intp)
        frac = (positions - idx).astype(np.float32)
        out = combined[idx] * (1.0 - frac) + combined[idx + 1] * frac
        next_pos = float(positions[-1] + self._step)
        consume = int(next_pos)
        if consume >= combined.size:
            self._phase = next_pos - (combined.size - 1)
            self._carry = combined[-1:].copy()
        else:
            self._phase = next_pos - consume
            self._carry = combined[consume:].copy()
        return out.astype(np.float32, copy=False)


def _wasapi_interfaces():
    import comtypes
    from comtypes import COMMETHOD, GUID, HRESULT, IUnknown

    class IAudioCaptureClient(IUnknown):
        _iid_ = GUID("{C8ADBD64-E71E-48a0-A4DE-185C395CD317}")
        _methods_ = [
            COMMETHOD([], HRESULT, "GetBuffer",
                      (["out"], POINTER(POINTER(c_byte)), "ppData"),
                      (["out"], POINTER(c_uint32), "pNumFramesToRead"),
                      (["out"], POINTER(c_ulong), "pdwFlags"),
                      (["out"], POINTER(c_uint64), "pu64DevicePosition"),
                      (["out"], POINTER(c_uint64), "pu64QPCPosition")),
            COMMETHOD([], HRESULT, "ReleaseBuffer", (["in"], c_uint32, "NumFramesRead")),
            COMMETHOD([], HRESULT, "GetNextPacketSize", (["out"], POINTER(c_uint32), "pNumFramesInNextPacket")),
        ]

    class IAudioClient(IUnknown):
        _iid_ = GUID("{1CB9AD4C-DBFA-4c32-B178-C2F568A703B2}")
        _methods_ = [
            COMMETHOD([], HRESULT, "Initialize",
                      (["in"], c_int, "ShareMode"), (["in"], c_ulong, "StreamFlags"),
                      (["in"], c_int64, "hnsBufferDuration"), (["in"], c_int64, "hnsPeriodicity"),
                      (["in"], POINTER(_WAVEFORMATEX), "pFormat"), (["in"], POINTER(GUID), "AudioSessionGuid")),
            COMMETHOD([], HRESULT, "GetBufferSize", (["out"], POINTER(c_uint32), "pNumBufferFrames")),
            COMMETHOD([], HRESULT, "GetStreamLatency", (["out"], POINTER(c_int64), "phnsLatency")),
            COMMETHOD([], HRESULT, "GetCurrentPadding", (["out"], POINTER(c_uint32), "pNumPaddingFrames")),
            COMMETHOD([], HRESULT, "IsFormatSupported",
                      (["in"], c_int, "ShareMode"), (["in"], POINTER(_WAVEFORMATEX), "pFormat"),
                      (["out"], POINTER(POINTER(_WAVEFORMATEX)), "ppClosestMatch")),
            COMMETHOD([], HRESULT, "GetMixFormat", (["out"], POINTER(POINTER(_WAVEFORMATEX)), "ppDeviceFormat")),
            COMMETHOD([], HRESULT, "GetDevicePeriod",
                      (["out"], POINTER(c_int64), "phnsDefaultDevicePeriod"),
                      (["out"], POINTER(c_int64), "phnsMinimumDevicePeriod")),
            COMMETHOD([], HRESULT, "Start"),
            COMMETHOD([], HRESULT, "Stop"),
            COMMETHOD([], HRESULT, "Reset"),
            COMMETHOD([], HRESULT, "SetEventHandle", (["in"], c_void_p, "eventHandle")),
            COMMETHOD([], HRESULT, "GetService",
                      (["in"], POINTER(GUID), "riid"), (["out"], POINTER(c_void_p), "ppv")),
        ]

    class IMMDevice(IUnknown):
        _iid_ = GUID("{D666063F-1587-4E43-81F1-B948E807363F}")
        _methods_ = [
            COMMETHOD([], HRESULT, "Activate",
                      (["in"], POINTER(GUID), "iid"), (["in"], c_ulong, "dwClsCtx"),
                      (["in"], c_void_p, "pActivationParams"), (["out"], POINTER(c_void_p), "ppInterface")),
        ]

    class IMMDeviceEnumerator(IUnknown):
        _iid_ = GUID("{A95664D2-9614-4F35-A746-DE8DB63617E6}")
        _methods_ = [
            COMMETHOD([], HRESULT, "EnumAudioEndpoints",
                      (["in"], c_int, "dataFlow"), (["in"], c_ulong, "dwStateMask"),
                      (["out"], POINTER(c_void_p), "ppDevices")),
            COMMETHOD([], HRESULT, "GetDefaultAudioEndpoint",
                      (["in"], c_int, "dataFlow"), (["in"], c_int, "role"),
                      (["out"], POINTER(POINTER(IMMDevice)), "ppEndpoint")),
        ]

    return comtypes, GUID, IMMDeviceEnumerator, IAudioClient, IAudioCaptureClient


# ----- macOS -----------------------------------------------------------------------------------------
_CORE_AUDIO = "/System/Library/Frameworks/CoreAudio.framework/CoreAudio"
_SYSTEM_OBJECT = 1
_VIEWER = "compAInion"  # Plays her voice, and other apps at a lower volume while she talks: heard twice otherwise.
_ALLOWED, _REFUSED, _NOT_ASKED = 0, 1, 2
_NOT_ALLOWED = ("compAInion may not record system audio. Allow it in System Settings, Privacy & Security, "
                "Screen & System Audio Recording.")


def _four(code):
    return int.from_bytes(code.encode("ascii"), "big")


class _PropertyAddress(Structure):
    _fields_ = [("mSelector", c_uint32), ("mScope", c_uint32), ("mElement", c_uint32)]


class _StreamFormat(Structure):  # AudioStreamBasicDescription
    _fields_ = [("mSampleRate", ctypes.c_double), ("mFormatID", c_uint32), ("mFormatFlags", c_uint32),
                ("mBytesPerPacket", c_uint32), ("mFramesPerPacket", c_uint32), ("mBytesPerFrame", c_uint32),
                ("mChannelsPerFrame", c_uint32), ("mBitsPerChannel", c_uint32), ("mReserved", c_uint32)]


class _AudioBuffer(Structure):
    _fields_ = [("mNumberChannels", c_uint32), ("mDataByteSize", c_uint32), ("mData", c_void_p)]


class _AudioBufferList(Structure):
    _fields_ = [("mNumberBuffers", c_uint32), ("mBuffers", _AudioBuffer * 1)]


_RENDER = ctypes.CFUNCTYPE(ctypes.c_int32, c_uint32, c_void_p, POINTER(_AudioBufferList), c_void_p, c_void_p, c_void_p,
                           c_void_p)


def _core_audio():
    audio = ctypes.CDLL(_CORE_AUDIO)
    address = POINTER(_PropertyAddress)
    audio.AudioObjectGetPropertyDataSize.argtypes = [c_uint32, address, c_uint32, c_void_p, POINTER(c_uint32)]
    audio.AudioObjectGetPropertyData.argtypes = [c_uint32, address, c_uint32, c_void_p, POINTER(c_uint32), c_void_p]
    audio.AudioHardwareCreateProcessTap.argtypes = [c_void_p, POINTER(c_uint32)]
    audio.AudioHardwareDestroyProcessTap.argtypes = [c_uint32]
    audio.AudioHardwareCreateAggregateDevice.argtypes = [c_void_p, POINTER(c_uint32)]
    audio.AudioHardwareDestroyAggregateDevice.argtypes = [c_uint32]
    audio.AudioDeviceCreateIOProcID.argtypes = [c_uint32, _RENDER, c_void_p, POINTER(c_void_p)]
    audio.AudioDeviceDestroyIOProcID.argtypes = [c_uint32, c_void_p]
    audio.AudioDeviceStart.argtypes = audio.AudioDeviceStop.argtypes = [c_uint32, c_void_p]
    return audio


def _core_audio_value(audio, item, selector, value):
    address, size = _PropertyAddress(_four(selector), _four("glob"), 0), c_uint32(ctypes.sizeof(value))
    return value if audio.AudioObjectGetPropertyData(item, byref(address), 0, None, byref(size), byref(value)) == 0 else None


def _her_processes(audio):
    """The Core Audio objects of the app that plays her voice."""
    address, size = _PropertyAddress(_four("prs#"), _four("glob"), 0), c_uint32()
    if audio.AudioObjectGetPropertyDataSize(_SYSTEM_OBJECT, byref(address), 0, None, byref(size)):
        return []
    processes = (c_uint32 * (size.value // 4))()
    if audio.AudioObjectGetPropertyData(_SYSTEM_OBJECT, byref(address), 0, None, byref(size), processes):
        return []
    system, found = ctypes.CDLL("/usr/lib/libSystem.B.dylib"), []
    for process in processes[:size.value // 4]:
        pid, path = _core_audio_value(audio, process, "ppid", c_int()), ctypes.create_string_buffer(4096)
        if pid and system.proc_pidpath(pid, path, len(path)) > 0 and Path(path.value.decode(errors="replace")).name == _VIEWER:
            found.append(process)
    return found


def _audio_capture_permission():
    """Whether macOS lets this process hear other apps. Without it a tap gives silence and no error, and there is no
    public way to ask. None when it can't be told."""
    try:
        foundation = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        foundation.CFStringCreateWithCString.restype = c_void_p
        foundation.CFStringCreateWithCString.argtypes = [c_void_p, ctypes.c_char_p, c_uint32]
        foundation.CFRelease.argtypes = [c_void_p]
        preflight = ctypes.CDLL("/System/Library/PrivateFrameworks/TCC.framework/TCC").TCCAccessPreflight
    except (OSError, AttributeError):
        return None
    preflight.argtypes = [c_void_p, c_void_p]
    service = foundation.CFStringCreateWithCString(None, b"kTCCServiceAudioCapture", 0x08000100)
    try:
        return preflight(service, None)
    finally:
        foundation.CFRelease(service)


class _Tap:
    """What every app plays, except compAInion itself, mixed to stereo. It goes on being heard. receive(raw bytes) is
    called on Core Audio's own thread."""

    def __init__(self, receive):
        import objc

        self.audio = audio = _core_audio()
        self.tap, self.device, self.render = c_uint32(), c_uint32(), c_void_p()
        self.started = False

        def render(_device, _now, data, _time, _output, _output_time, _client):
            buffers = data.contents
            if buffers.mNumberBuffers and buffers.mBuffers[0].mData:
                receive(ctypes.string_at(buffers.mBuffers[0].mData, buffers.mBuffers[0].mDataByteSize))
            return 0

        self.callback = _RENDER(render)  # Kept for as long as Core Audio may call it.
        try:
            try:
                description = objc.lookUpClass("CATapDescription").alloc()
                self.create = audio.AudioHardwareCreateProcessTap
            except (objc.nosuchclass_error, AttributeError):
                raise RuntimeError("it needs macOS 14.2 or newer") from None
            description = description.initStereoGlobalTapButExcludeProcesses_(_her_processes(audio))
            description.setName_("compAInion")
            description.setPrivate_(True)
            self.check(self.create(objc.pyobjc_id(description), byref(self.tap)), "tap the computer's sound")
            self.format = _core_audio_value(audio, self.tap, "tfmt", _StreamFormat())
            if self.format is None or not self.format.mSampleRate or not self.format.mChannelsPerFrame:
                raise RuntimeError("macOS did not say how the sound is stored")
            uid = str(description.UUID().UUIDString())
            from Foundation import NSUUID, NSDictionary

            options = NSDictionary.dictionaryWithDictionary_({
                "uid": str(NSUUID.UUID().UUIDString()), "name": "compAInion", "private": True,
                "taps": [{"uid": uid, "drift": True}]})
            self.check(audio.AudioHardwareCreateAggregateDevice(objc.pyobjc_id(options), byref(self.device)),
                       "open the computer's sound")
            self.check(audio.AudioDeviceCreateIOProcID(self.device, self.callback, None, byref(self.render)),
                       "read the computer's sound")
        except BaseException:
            self.close()
            raise

    @staticmethod
    def check(status, action):
        if status:
            raise RuntimeError(f"macOS could not {action} (error {status})")

    def start(self):
        self.check(self.audio.AudioDeviceStart(self.device, self.render), "start the computer's sound")
        self.started = True

    def close(self):
        if self.render:
            if self.started:
                self.audio.AudioDeviceStop(self.device, self.render)
            self.audio.AudioDeviceDestroyIOProcID(self.device, self.render)
        if self.device:
            self.audio.AudioHardwareDestroyAggregateDevice(self.device)
        if self.tap:
            self.audio.AudioHardwareDestroyProcessTap(self.tap)
        self.tap, self.device, self.render, self.started = c_uint32(), c_uint32(), c_void_p(), False


class SystemAudioStream:
    """Loopback capture stream with the same callback shape as sounddevice.InputStream."""

    def __init__(self, samplerate=RATE, blocksize=512, callback=None):
        self.samplerate = int(samplerate)
        self.blocksize = int(blocksize)
        self.callback = callback
        self._stop = Event()
        self._ready = Event()
        self._error = None
        self._thread = None

    def __enter__(self):
        self._stop.clear()
        self._ready.clear()
        self._error = None
        self._thread = Thread(target=self._run_core_audio if sys.platform == "darwin" else self._run,
                              name="computer-audio", daemon=True)
        self._thread.start()
        self._ready.wait(timeout=5.0)
        if self._error is not None:
            self.close()
            raise RuntimeError(f"Computer audio capture failed: {self._error}") from self._error
        if not self._ready.is_set():
            self.close()
            raise RuntimeError("Computer audio capture timed out while starting.")
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()

    def close(self):
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None

    def _run_core_audio(self):
        tap, status = None, _Status()
        received = Queue(maxsize=400)  # About four seconds.

        def receive(raw):
            try:
                received.put_nowait(raw)
            except Full:
                status.input_overflow = True

        try:
            permission = _audio_capture_permission()
            if permission == _REFUSED:
                raise RuntimeError(_NOT_ALLOWED)
            tap = _Tap(receive)
            tap.start()  # The first time, macOS asks the user. Until they answer there is only silence.
            self._ready.set()
            pending, resampler = np.empty(0, dtype=np.float32), LinearResampler(tap.format.mSampleRate, self.samplerate)
            next_check = monotonic() + 0.5
            while not self._stop.is_set():
                if permission == _NOT_ASKED and monotonic() >= next_check:
                    next_check = monotonic() + 0.5
                    permission = _audio_capture_permission()
                    if permission == _REFUSED:
                        raise RuntimeError(_NOT_ALLOWED)
                    if permission == _ALLOWED:  # A tap from before the answer stays silent.
                        tap.close()
                        tap = _Tap(receive)
                        tap.start()
                try:
                    raw = received.get(timeout=0.05)
                except Empty:
                    continue
                channels, size = tap.format.mChannelsPerFrame, tap.format.mBytesPerFrame
                resampled = resampler.process(decode_pcm(raw, len(raw) // size, channels, tap.format.mBitsPerChannel, True))
                pending = np.concatenate((pending, resampled)) if pending.size else resampled
                while pending.size >= self.blocksize:
                    block, pending = pending[:self.blocksize], pending[self.blocksize:]
                    if self.callback is not None:
                        self.callback(block[:, None], self.blocksize, None, status)
                    status = _Status()
            if pending.size and self.callback is not None:
                self.callback(pending[:, None], pending.size, None, status)
        except Exception as error:
            if self._ready.is_set():
                print(f"Computer audio stopped: {error}", file=sys.stderr, flush=True)
            else:
                self._error = error
                self._ready.set()
        finally:
            if tap is not None:
                tap.close()

    def _run(self):
        comtypes, GUID, IMMDeviceEnumerator, IAudioClient, IAudioCaptureClient = _wasapi_interfaces()
        com_initialized = False
        try:
            comtypes.CoInitializeEx(comtypes.COINIT_MULTITHREADED)
            com_initialized = True
        except OSError as error:
            # RPC_E_CHANGED_MODE means COM is already initialized on this thread; we can still use it.
            if getattr(error, "winerror", None) != -2147417850:
                self._error = error
                self._ready.set()
                return

        fmt_ptr = None
        client = None
        started = False
        try:
            enumerator = comtypes.CoCreateInstance(
                GUID("{BCDE0395-E52F-467C-8E3D-C4579291692E}"), IMMDeviceEnumerator
            )
            device = enumerator.GetDefaultAudioEndpoint(_E_RENDER, _E_CONSOLE)
            raw_client = device.Activate(byref(IAudioClient._iid_), _CLSCTX_ALL, None)
            client = ctypes.cast(raw_client, POINTER(IAudioClient))
            fmt_ptr = client.GetMixFormat()
            fmt = fmt_ptr.contents

            if fmt.wFormatTag == _WAVE_FORMAT_IEEE_FLOAT:
                is_float = True
            elif fmt.wFormatTag == _WAVE_FORMAT_PCM:
                is_float = False
            elif fmt.wFormatTag == _WAVE_FORMAT_EXTENSIBLE:
                ext = ctypes.cast(fmt_ptr, POINTER(_WAVEFORMATEXTENSIBLE)).contents
                if _is_subformat_float(ext.SubFormat):
                    is_float = True
                elif _is_subformat_pcm(ext.SubFormat):
                    is_float = False
                else:
                    raise RuntimeError("Unsupported WASAPI extensible audio subformat.")
            else:
                raise RuntimeError(f"Unsupported WASAPI format tag: {fmt.wFormatTag}")

            channels = int(fmt.nChannels)
            src_rate = int(fmt.nSamplesPerSec)
            bits = int(fmt.wBitsPerSample)
            bytes_per_frame = int(fmt.nBlockAlign)

            # 200 ms shared-mode loopback buffer.
            client.Initialize(_AUDCLNT_SHAREMODE_SHARED, _AUDCLNT_STREAMFLAGS_LOOPBACK, 2_000_000, 0, fmt_ptr, None)
            raw_capture = client.GetService(byref(IAudioCaptureClient._iid_))
            capture = ctypes.cast(raw_capture, POINTER(IAudioCaptureClient))
            client.Start()
            started = True

            resampler = LinearResampler(src_rate, self.samplerate)
            pending = np.empty(0, dtype=np.float32)
            status = _Status()
            self._ready.set()

            while not self._stop.is_set():
                try:
                    packet_frames = capture.GetNextPacketSize()
                except OSError:
                    break
                if packet_frames == 0:
                    self._stop.wait(0.01)
                    continue
                while packet_frames > 0 and not self._stop.is_set():
                    data_ptr, num_frames, flags, _, _ = capture.GetBuffer()
                    try:
                        if num_frames > 0:
                            if flags & _AUDCLNT_BUFFERFLAGS_SILENT:
                                mono = np.zeros(num_frames, dtype=np.float32)
                            else:
                                raw = ctypes.string_at(data_ptr, num_frames * bytes_per_frame)
                                mono = decode_pcm(raw, num_frames, channels, bits, is_float)
                            resampled = resampler.process(mono)
                            if resampled.size:
                                pending = np.concatenate((pending, resampled)) if pending.size else resampled
                                while pending.size >= self.blocksize:
                                    block = pending[:self.blocksize]
                                    pending = pending[self.blocksize:]
                                    if self.callback is not None:
                                        self.callback(block[:, None], self.blocksize, None, status)
                    finally:
                        capture.ReleaseBuffer(num_frames)
                    try:
                        packet_frames = capture.GetNextPacketSize()
                    except OSError:
                        packet_frames = 0
                        self._stop.set()

            if pending.size and self.callback is not None:
                self.callback(pending[:, None], pending.size, None, status)
        except Exception as error:
            if not self._ready.is_set():
                self._error = error
                self._ready.set()
        finally:
            if started and client is not None:
                try:
                    client.Stop()
                except OSError:
                    pass
            if fmt_ptr is not None:
                ctypes.windll.ole32.CoTaskMemFree(fmt_ptr)
            if com_initialized:
                comtypes.CoUninitialize()
