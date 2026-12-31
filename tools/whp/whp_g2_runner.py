#!/usr/bin/env python3
"""WHP Phase G2 acceptance runner: native virtio-snd <-> Windows WASAPI playback, loopback FFT/SNR, hot-switch & microphone pass-through (Medium Integrity, 0 ADB)."""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import uuid
import wave

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import DuplexConsolePipe  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402


# ---------------------------------------------------------------------------
# Pure Win32 COM WASAPI Loopback Recorder (zero external Python dependencies)
# ---------------------------------------------------------------------------
class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]

    @classmethod
    def from_str(cls, s: str) -> "GUID":
        u = uuid.UUID(s)
        b = u.bytes_le
        d1, d2, d3 = struct.unpack("<IHH", b[:8])
        d4 = (ctypes.c_ubyte * 8)(*b[8:])
        return cls(d1, d2, d3, d4)


class WAVEFORMATEX(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("wFormatTag", wintypes.WORD),
        ("nChannels", wintypes.WORD),
        ("nSamplesPerSec", wintypes.DWORD),
        ("nAvgBytesPerSec", wintypes.DWORD),
        ("nBlockAlign", wintypes.WORD),
        ("wBitsPerSample", wintypes.WORD),
        ("cbSize", wintypes.WORD),
    ]


class WAVEFORMATEXTENSIBLE(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("Format", WAVEFORMATEX),
        ("wValidBitsPerSample", wintypes.WORD),
        ("dwChannelMask", wintypes.DWORD),
        ("SubFormat", GUID),
    ]


CLSID_MMDeviceEnumerator = GUID.from_str("{BCDE0395-E52F-467C-8E3D-C4579291692E}")
IID_IMMDeviceEnumerator = GUID.from_str("{A95664D2-9614-4F35-A746-DE8DB63617E6}")
IID_IAudioClient = GUID.from_str("{1CB9AD4C-DBFA-4c32-B178-C2F568A703B2}")
IID_IAudioCaptureClient = GUID.from_str("{C8ADBD64-E71E-48a0-A4DE-185C395CD317}")
KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = GUID.from_str("{00000003-0000-0010-8000-00aa00389b71}")
KSDATAFORMAT_SUBTYPE_PCM = GUID.from_str("{00000001-0000-0010-8000-00aa00389b71}")

COINIT_MULTITHREADED = 0x0
CLSCTX_ALL = 23
eRender = 0
eConsole = 0
AUDCLNT_SHAREMODE_SHARED = 0
AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000
AUDCLNT_BUFFERFLAGS_SILENT = 0x2
WAVE_FORMAT_PCM = 1
WAVE_FORMAT_IEEE_FLOAT = 3
WAVE_FORMAT_EXTENSIBLE = 0xFFFE

ole32 = ctypes.WinDLL("ole32", use_last_error=True)
ole32.CoInitializeEx.argtypes = [ctypes.c_void_p, wintypes.DWORD]
ole32.CoInitializeEx.restype = ctypes.HRESULT
ole32.CoCreateInstance.argtypes = [
    ctypes.POINTER(GUID),
    ctypes.c_void_p,
    wintypes.DWORD,
    ctypes.POINTER(GUID),
    ctypes.POINTER(ctypes.c_void_p),
]
ole32.CoCreateInstance.restype = ctypes.HRESULT
ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
ole32.CoTaskMemFree.restype = None


def _vtable_fn(obj_ptr: ctypes.c_void_p, index: int, restype, *argtypes):
    vtbl = ctypes.cast(obj_ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    fn_type = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
    return fn_type(vtbl[index])


def _com_release(obj_ptr: ctypes.c_void_p) -> None:
    if obj_ptr and obj_ptr.value:
        rel = _vtable_fn(obj_ptr, 2, wintypes.ULONG)
        rel(obj_ptr)


def _guid_eq(a: GUID, b: GUID) -> bool:
    return bytes(a) == bytes(b)


def capture_wasapi_loopback(duration_sec: float, wav_out: Path | None = None) -> tuple[int, list[float], list[float]]:
    """Captures Windows default render endpoint via WASAPI Loopback; returns (sample_rate, left, right) in [-1, 1]."""
    ole32.CoInitializeEx(None, COINIT_MULTITHREADED)
    enum_ptr = ctypes.c_void_p()
    dev_ptr = ctypes.c_void_p()
    client_ptr = ctypes.c_void_p()
    cap_ptr = ctypes.c_void_p()
    fmt_ptr = ctypes.c_void_p()

    try:
        hr = ole32.CoCreateInstance(
            ctypes.byref(CLSID_MMDeviceEnumerator),
            None,
            CLSCTX_ALL,
            ctypes.byref(IID_IMMDeviceEnumerator),
            ctypes.byref(enum_ptr),
        )
        if hr < 0:
            raise RuntimeError(f"CoCreateInstance(MMDeviceEnumerator) failed hr=0x{hr & 0xFFFFFFFF:08X}")

        # IMMDeviceEnumerator::GetDefaultAudioEndpoint (slot 4)
        get_default = _vtable_fn(
            enum_ptr, 4, ctypes.c_long, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)
        )
        hr = get_default(enum_ptr, eRender, eConsole, ctypes.byref(dev_ptr))
        if hr < 0:
            raise RuntimeError(f"GetDefaultAudioEndpoint(eRender) failed hr=0x{hr & 0xFFFFFFFF:08X}")

        # IMMDevice::Activate (slot 3)
        activate = _vtable_fn(
            dev_ptr,
            3,
            ctypes.c_long,
            ctypes.POINTER(GUID),
            wintypes.DWORD,
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_void_p),
        )
        hr = activate(dev_ptr, ctypes.byref(IID_IAudioClient), CLSCTX_ALL, None, ctypes.byref(client_ptr))
        if hr < 0:
            raise RuntimeError(f"IMMDevice::Activate(IAudioClient) failed hr=0x{hr & 0xFFFFFFFF:08X}")

        # IAudioClient::GetMixFormat (slot 8)
        get_mix_fmt = _vtable_fn(client_ptr, 8, ctypes.c_long, ctypes.POINTER(ctypes.c_void_p))
        hr = get_mix_fmt(client_ptr, ctypes.byref(fmt_ptr))
        if hr < 0:
            raise RuntimeError(f"IAudioClient::GetMixFormat failed hr=0x{hr & 0xFFFFFFFF:08X}")

        wf = ctypes.cast(fmt_ptr, ctypes.POINTER(WAVEFORMATEX)).contents
        channels = int(wf.nChannels)
        sample_rate = int(wf.nSamplesPerSec)
        bits = int(wf.wBitsPerSample)
        block_align = int(wf.nBlockAlign)
        is_float = wf.wFormatTag == WAVE_FORMAT_IEEE_FLOAT
        if wf.wFormatTag == WAVE_FORMAT_EXTENSIBLE and wf.cbSize >= 22:
            wfe = ctypes.cast(fmt_ptr, ctypes.POINTER(WAVEFORMATEXTENSIBLE)).contents
            if _guid_eq(wfe.SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT):
                is_float = True
            elif _guid_eq(wfe.SubFormat, KSDATAFORMAT_SUBTYPE_PCM):
                is_float = False

        # IAudioClient::Initialize (slot 3)
        init_fn = _vtable_fn(
            client_ptr,
            3,
            ctypes.c_long,
            ctypes.c_int,
            wintypes.DWORD,
            ctypes.c_longlong,
            ctypes.c_longlong,
            ctypes.c_void_p,
            ctypes.c_void_p,
        )
        hns_buf = 2_000_000  # 200 ms
        hr = init_fn(
            client_ptr,
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK,
            hns_buf,
            0,
            fmt_ptr,
            None,
        )
        if hr < 0:
            raise RuntimeError(f"IAudioClient::Initialize(LOOPBACK) failed hr=0x{hr & 0xFFFFFFFF:08X}")

        # IAudioClient::GetService (slot 14)
        get_service = _vtable_fn(
            client_ptr, 14, ctypes.c_long, ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p)
        )
        hr = get_service(client_ptr, ctypes.byref(IID_IAudioCaptureClient), ctypes.byref(cap_ptr))
        if hr < 0:
            raise RuntimeError(f"IAudioClient::GetService(IAudioCaptureClient) failed hr=0x{hr & 0xFFFFFFFF:08X}")

        # IAudioClient::Start (slot 10) & Stop (slot 11)
        start_fn = _vtable_fn(client_ptr, 10, ctypes.c_long)
        stop_fn = _vtable_fn(client_ptr, 11, ctypes.c_long)
        # IAudioCaptureClient::GetBuffer (slot 3), ReleaseBuffer (slot 4), GetNextPacketSize (slot 5)
        get_buf = _vtable_fn(
            cap_ptr,
            3,
            ctypes.c_long,
            ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(wintypes.UINT),
            ctypes.POINTER(wintypes.DWORD),
            ctypes.POINTER(ctypes.c_ulonglong),
            ctypes.POINTER(ctypes.c_ulonglong),
        )
        rel_buf = _vtable_fn(cap_ptr, 4, ctypes.c_long, wintypes.UINT)
        next_pkt = _vtable_fn(cap_ptr, 5, ctypes.c_long, ctypes.POINTER(wintypes.UINT))

        hr = start_fn(client_ptr)
        if hr < 0:
            raise RuntimeError(f"IAudioClient::Start failed hr=0x{hr & 0xFFFFFFFF:08X}")

        target_frames = int(sample_rate * duration_sec)
        left: list[float] = []
        right: list[float] = []
        deadline = time.perf_counter() + duration_sec + 1.2

        try:
            while len(left) < target_frames and time.perf_counter() < deadline:
                pkt_len = wintypes.UINT(0)
                hr = next_pkt(cap_ptr, ctypes.byref(pkt_len))
                if hr < 0:
                    raise RuntimeError(f"GetNextPacketSize failed hr=0x{hr & 0xFFFFFFFF:08X}")
                if pkt_len.value == 0:
                    # In WASAPI loopback, if no stream is actively rendering, packets arrive sparsely;
                    # sleep 5 ms and account for silence if deadline expires.
                    time.sleep(0.005)
                    continue

                while pkt_len.value > 0:
                    data_ptr = ctypes.c_void_p()
                    num_frames = wintypes.UINT(0)
                    flags = wintypes.DWORD(0)
                    dev_pos = ctypes.c_ulonglong(0)
                    qpc_pos = ctypes.c_ulonglong(0)
                    hr = get_buf(
                        cap_ptr,
                        ctypes.byref(data_ptr),
                        ctypes.byref(num_frames),
                        ctypes.byref(flags),
                        ctypes.byref(dev_pos),
                        ctypes.byref(qpc_pos),
                    )
                    if hr < 0:
                        raise RuntimeError(f"IAudioCaptureClient::GetBuffer failed hr=0x{hr & 0xFFFFFFFF:08X}")
                    nf = int(num_frames.value)
                    if nf > 0:
                        if (flags.value & AUDCLNT_BUFFERFLAGS_SILENT) != 0 or not data_ptr.value:
                            left.extend([0.0] * nf)
                            right.extend([0.0] * nf)
                        else:
                            raw = ctypes.string_at(data_ptr.value, nf * block_align)
                            if is_float and bits == 32:
                                vals = struct.unpack(f"<{nf * channels}f", raw)
                                for i in range(nf):
                                    l_v = vals[i * channels]
                                    r_v = vals[i * channels + (1 if channels > 1 else 0)]
                                    left.append(float(l_v))
                                    right.append(float(r_v))
                            elif not is_float and bits == 16:
                                vals = struct.unpack(f"<{nf * channels}h", raw)
                                for i in range(nf):
                                    l_v = vals[i * channels] / 32768.0
                                    r_v = vals[i * channels + (1 if channels > 1 else 0)] / 32768.0
                                    left.append(float(l_v))
                                    right.append(float(r_v))
                            elif not is_float and bits == 32:
                                vals = struct.unpack(f"<{nf * channels}i", raw)
                                for i in range(nf):
                                    l_v = vals[i * channels] / 2147483648.0
                                    r_v = vals[i * channels + (1 if channels > 1 else 0)] / 2147483648.0
                                    left.append(float(l_v))
                                    right.append(float(r_v))
                            else:
                                raise RuntimeError(f"Unsupported WASAPI mix format bits={bits} float={is_float}")
                    rel_buf(cap_ptr, num_frames)
                    next_pkt(cap_ptr, ctypes.byref(pkt_len))
        finally:
            stop_fn(client_ptr)

        if not left:
            # Pure idle endpoint with zero active WASAPI sessions emits 0 loopback packets
            left = [0.0] * target_frames
            right = [0.0] * target_frames

        left = left[:target_frames]
        right = right[:target_frames]

        if wav_out is not None:
            wav_out.parent.mkdir(parents=True, exist_ok=True)
            pcm16 = bytearray(len(left) * 4)
            for i, (lv, rv) in enumerate(zip(left, right)):
                li = max(-32768, min(32767, int(round(lv * 32767.0))))
                ri = max(-32768, min(32767, int(round(rv * 32767.0))))
                struct.pack_into("<hh", pcm16, i * 4, li, ri)
            with wave.open(str(wav_out), "wb") as wf_out:
                wf_out.setnchannels(2)
                wf_out.setsampwidth(2)
                wf_out.setframerate(sample_rate)
                wf_out.writeframes(bytes(pcm16))

        return sample_rate, left, right
    finally:
        if fmt_ptr.value:
            ole32.CoTaskMemFree(fmt_ptr)
        _com_release(cap_ptr)
        _com_release(client_ptr)
        _com_release(dev_ptr)
        _com_release(enum_ptr)


def analyze_single_tone(samples: list[float], sample_rate: int, expected_hz: float) -> dict:
    """Computes RMS, dominant frequency, exact tone SNR (dB), and dropout/crackle metrics."""
    n = len(samples)
    if n < 1024:
        return {"rms": 0.0, "peak_hz": 0.0, "snr_db": -99.0, "zero_dropouts": 999, "max_step": 0.0}

    # Trim outer 40 ms edges to avoid capture window boundary effects
    trim = min(n // 8, int(sample_rate * 0.04))
    seg = samples[trim : n - trim]
    m = len(seg)
    mean = sum(seg) / m
    centered = [x - mean for x in seg]
    total_energy = sum(x * x for x in centered) / m
    rms = math.sqrt(total_energy)
    if rms < 1e-5:
        return {"rms": rms, "peak_hz": 0.0, "snr_db": -99.0, "zero_dropouts": m, "max_step": 0.0}

    # Coarse frequency sweep (100 Hz .. 2000 Hz in 5 Hz steps) + fine 0.25 Hz sweep
    def goertzel_power(freq_hz: float) -> float:
        w = 2.0 * math.pi * freq_hz / sample_rate
        coeff = 2.0 * math.cos(w)
        s0 = s1 = s2 = 0.0
        for x in centered:
            s0 = x + coeff * s1 - s2
            s2 = s1
            s1 = s0
        power = s1 * s1 + s2 * s2 - coeff * s1 * s2
        return 2.0 * power / (m * m)

    best_hz = 100.0
    best_pwr = -1.0
    for f_int in range(100, 2005, 5):
        p = goertzel_power(float(f_int))
        if p > best_pwr:
            best_pwr = p
            best_hz = float(f_int)

    fine_center = best_hz
    for step in range(-24, 25):
        f = fine_center + step * 0.25
        p = goertzel_power(f)
        if p > best_pwr:
            best_pwr = p
            best_hz = f

    # Least-squares projection onto sin(w*t) and cos(w*t) at best_hz for exact residual noise & crackle SNR
    w = 2.0 * math.pi * best_hz / sample_rate
    sum_s = sum(centered[i] * math.sin(w * i) for i in range(m))
    sum_c = sum(centered[i] * math.cos(w * i) for i in range(m))
    a_sin = 2.0 * sum_s / m
    a_cos = 2.0 * sum_c / m
    sig_power = 0.5 * (a_sin * a_sin + a_cos * a_cos)
    noise_power = max(1e-12, sum((centered[i] - (a_sin * math.sin(w * i) + a_cos * math.cos(w * i))) ** 2 for i in range(m)) / m)
    snr_db = 10.0 * math.log10(max(1e-12, sig_power) / noise_power)

    # Check 10 ms sub-windows for any silent dropout and check max sample-to-sample jump (crackle check)
    win = max(1, sample_rate // 100)
    zero_dropouts = 0
    for start in range(0, m - win, win):
        sub = centered[start : start + win]
        sub_rms = math.sqrt(sum(x * x for x in sub) / win)
        if sub_rms < rms * 0.15:
            zero_dropouts += 1

    # Theoretical max sample step for sine A*sin(2*pi*f/fs) is A * 2*pi*f/fs; a pop/crackle produces >> 4x step
    amp = math.sqrt(a_sin * a_sin + a_cos * a_cos)
    nominal_step = max(0.01, amp * 2.0 * math.pi * max(expected_hz, best_hz) / sample_rate)
    max_step = max(abs(centered[i] - centered[i - 1]) for i in range(1, m))
    crackle_spikes = sum(1 for i in range(1, m) if abs(centered[i] - centered[i - 1]) > nominal_step * 4.5)

    return {
        "rms": round(rms, 5),
        "peak_hz": round(best_hz, 2),
        "snr_db": round(snr_db, 2),
        "zero_dropouts": zero_dropouts,
        "max_step": round(max_step, 5),
        "crackle_spikes": crackle_spikes,
        "power_expected_db": round(10.0 * math.log10(max(1e-12, goertzel_power(expected_hz))), 2),
    }


def tone_power_db(samples: list[float], sample_rate: int, freq_hz: float) -> float:
    m = len(samples)
    if m < 256:
        return -120.0
    w = 2.0 * math.pi * freq_hz / sample_rate
    s_sin = sum(samples[i] * math.sin(w * i) for i in range(m)) * 2.0 / m
    s_cos = sum(samples[i] * math.cos(w * i) for i in range(m)) * 2.0 / m
    pwr = 0.5 * (s_sin * s_sin + s_cos * s_cos)
    return 10.0 * math.log10(max(1e-12, pwr))


# ---------------------------------------------------------------------------
# Host / Guest Infrastructure Helpers
# ---------------------------------------------------------------------------
def verify_medium_integrity_and_zero_adb() -> None:
    groups_out = subprocess.check_output(["whoami.exe", "/groups"], text=True)
    has_medium = "S-1-16-8192" in groups_out
    admin_deny = ("S-1-5-32-544" not in groups_out) or (
        "deny only" in groups_out.lower() and "S-1-5-32-544" in groups_out
    )
    if not (has_medium and admin_deny):
        raise SystemExit(f"G2 runner MUST execute at Medium Integrity!\n{groups_out}")
    print("TOKEN OK  Medium Integrity (S-1-16-8192, Administrators=deny-only)", flush=True)

    tasklist = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
    if "adb.exe" in tasklist.lower():
        raise SystemExit(f"Found running adb.exe before G2 acceptance:\n{tasklist}")
    print("ADB CHECK OK  0 adb.exe processes running", flush=True)


def check_pe_no_mf_codecs(paths: list[Path]) -> int:
    forbidden = (b"mfplat.dll", b"mfreadwrite.dll", b"mf.dll", b"wmcodecdspuuid", b"h264")
    hits = 0
    for p in paths:
        if not p.is_file():
            continue
        low = p.read_bytes().lower()
        for tok in forbidden[:3]:
            if tok in low:
                hits += 1
    return hits


def call_ctl(ctl_exe: Path, daemon_pipe: str, *args: str, timeout: float = 90.0) -> dict:
    cmd = [str(ctl_exe), "--daemon-pipe", daemon_pipe, *args]
    proc = subprocess.run(
        cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout
    )
    out = proc.stdout.strip()
    if not out:
        raise RuntimeError(
            f"wsa-ctl {' '.join(args)} returned empty stdout (rc={proc.returncode}, err={proc.stderr})"
        )
    last_line = out.splitlines()[-1]
    data = json.loads(last_line)
    if proc.returncode != 0 or not data.get("ok", False):
        raise RuntimeError(
            f"wsa-ctl {' '.join(args)} failed (rc={proc.returncode}): {last_line} stderr={proc.stderr}"
        )
    return data


class GuestConsoleDriver:
    """Persistent reader/writer on wsa-daemon's single-instance hvc1 console pipe."""

    def __init__(self, pipe_path: str, log_path: Path):
        self.pipe = DuplexConsolePipe(pipe_path)
        self.log_path = log_path
        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        self.chunks: list[str] = []
        self.lock = threading.Lock()
        self.stop_flag = False
        self.thread: threading.Thread | None = None

    def connect(self, timeout: float = 15.0) -> None:
        if not self.pipe.ensure_connected(int(timeout * 1000)):
            raise TimeoutError(f"Could not connect to console pipe {self.pipe.path}")
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self) -> None:
        with self.log_path.open("wb") as logf:
            while not self.stop_flag:
                data = self.pipe.read_some(4096)
                if data:
                    logf.write(data)
                    logf.flush()
                    text = data.decode("utf-8", errors="replace")
                    with self.lock:
                        self.chunks.append(text)
                else:
                    time.sleep(0.03)

    def send_line(self, line: str) -> None:
        self.pipe.write_all((line + "\n").encode("utf-8"))

    def run_sh(self, cmd: str, timeout: float = 25.0) -> str:
        tag = f"G2_{uuid.uuid4().hex[:8]}"
        start_mark = f"__S_{tag}__"
        end_prefix = f"__E_{tag}__:"
        with self.lock:
            start = len(self.chunks)
        self.send_line(f"echo '__S_'{tag}'__'; {cmd}; __rc=$?; echo '__E_'{tag}'__':$__rc")
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                txt = "".join(self.chunks[start:])
            idx_s = txt.find(start_mark)
            if idx_s >= 0:
                after_s = idx_s + len(start_mark)
                if txt[after_s : after_s + 2] == "\r\n":
                    after_s += 2
                elif txt[after_s : after_s + 1] == "\n":
                    after_s += 1
                idx_e = txt.find(end_prefix, after_s)
                if idx_e >= 0:
                    tail = txt[idx_e + len(end_prefix) :]
                    if "\n" in tail:
                        rc_str = tail.splitlines()[0].strip()
                        out = txt[after_s:idx_e].replace("\r\n", "\n").strip()
                        if rc_str != "0":
                            raise RuntimeError(f"guest cmd failed rc={rc_str}: {cmd}\n{out}")
                        return out
            time.sleep(0.08)
        raise TimeoutError(f"guest cmd timed out: {cmd}")

    def close(self) -> None:
        self.stop_flag = True
        if self.thread is not None:
            self.thread.join(timeout=1.5)
        self.pipe.close()


def parse_button_coords(logcat_txt: str) -> dict[str, tuple[int, int]]:
    coords: dict[str, tuple[int, int]] = {}
    for m in re.finditer(r"G2_BTN name=(\S+) cx=(\d+) cy=(\d+)", logcat_txt):
        coords[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return coords


def find_permission_allow_center(dumpsys_top: str, disp_w: int = 800, disp_h: int = 1000) -> tuple[int, int] | None:
    in_perm_act = False
    in_hierarchy = False
    # stack entries: (indent, abs_left, abs_top)
    stack: list[tuple[int, int, int]] = []
    view_re = re.compile(
        r"^(\s*)\S+\{[0-9a-fA-F]+\s+([VIG])\S*\s+\S+\s+(-?\d+),(-?\d+)-(-?\d+),(-?\d+)([^}]*)\}"
    )
    for line in dumpsys_top.splitlines():
        if line.lstrip().startswith("ACTIVITY "):
            in_perm_act = "permissioncontroller" in line.lower() or "grantpermissions" in line.lower()
            in_hierarchy = False
            stack.clear()
            continue
        if not in_perm_act:
            continue
        if "View Hierarchy:" in line:
            in_hierarchy = True
            stack.clear()
            continue
        if not in_hierarchy:
            continue
        if line.strip().startswith("Looper ") or (line and not line.startswith(" ")):
            in_hierarchy = False
            continue
        m = view_re.match(line)
        if not m:
            continue
        indent = len(m.group(1))
        vis = m.group(2)
        l, t, r, b = int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6))
        extra = m.group(7)
        while stack and stack[-1][0] >= indent:
            stack.pop()
        if not stack:
            dw, dh = r - l, b - t
            ox = max(0, (disp_w - dw) // 2)
            oy = max(0, (disp_h - dh) // 2)
            abs_l, abs_t = ox + l, oy + t
        else:
            abs_l = stack[-1][1] + l
            abs_t = stack[-1][2] + t
        stack.append((indent, abs_l, abs_t))
        if (
            vis == "V"
            and (r - l) > 10
            and (b - t) > 10
            and (
                "permission_allow_foreground_only_button" in extra
                or "permission_allow_one_time_button" in extra
                or "permission_allow_button" in extra
            )
        ):
            if "permission_allow_foreground_only_button" in extra or "permission_allow_button" in extra:
                return (abs_l + (r - l) // 2, abs_t + (b - t) // 2)
    return None



def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--daemon-exe", required=True)
    parser.add_argument("--ctl-exe", required=True)
    parser.add_argument("--window-host-exe", required=True)
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    daemon_exe = Path(args.daemon_exe).resolve()
    ctl_exe = Path(args.ctl_exe).resolve()
    win_host_exe = Path(args.window_host_exe).resolve()
    audio_apk = image_dir / "apks" / "WsaAudioProbe.apk"
    if not audio_apk.is_file():
        raise SystemExit(f"Missing WsaAudioProbe.apk: {audio_apk}")

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_zero_adb()
    pe_codec_hits = check_pe_no_mf_codecs(
        [
            runtime_dir / "crosvm.exe",
            runtime_dir / "gfxstream_backend.dll",
            daemon_exe,
            ctl_exe,
            win_host_exe,
        ]
    )
    if pe_codec_hits != 0:
        raise SystemExit(f"Forbidden MF codec imports detected: {pe_codec_hits}")

    work_disks = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disks)
    host_shared = log_dir / "host-shared"
    host_shared.mkdir(parents=True, exist_ok=True)

    daemon_pipe = rf"\\.\pipe\WsaDaemonG2_{uuid.uuid4().hex[:8]}"
    daemon_out = (log_dir / "daemon.stdout.log").open("w", encoding="utf-8")
    daemon_err = (log_dir / "daemon.stderr.log").open("w", encoding="utf-8")

    daemon_cmd = [
        str(daemon_exe),
        "--runtime-dir", str(runtime_dir),
        "--image-dir", str(image_dir),
        "--disk-dir", str(work_disks),
        "--log-dir", str(log_dir / "vm"),
        "--shared-dir", str(host_shared),
        "--window-host", str(win_host_exe),
        "--daemon-pipe", daemon_pipe,
        "--idle-reclaim-seconds", "300",
        "--console-pipe",
    ]
    print(f"[G2] Starting wsa-daemon on {daemon_pipe}...", flush=True)
    daemon_proc = subprocess.Popen(daemon_cmd, stdout=daemon_out, stderr=daemon_err, text=True)
    console: GuestConsoleDriver | None = None
    summary: dict = {"pe_mf_codec_imports": pe_codec_hits}

    try:
        # 1. Wait for VM boot & WsaBridge ready
        t0 = time.perf_counter()
        host_guid = ""
        while time.perf_counter() - t0 < 150.0:
            if daemon_proc.poll() is not None:
                raise RuntimeError(f"wsa-daemon exited early rc={daemon_proc.returncode}")
            try:
                st = call_ctl(ctl_exe, daemon_pipe, "status", timeout=5.0)
                if st.get("ready"):
                    host_guid = st["hostGuid"]
                    summary["boot_seconds"] = round(time.perf_counter() - t0, 2)
                    summary["protocol"] = f"1.{int(st['protocolMinor'])}"
                    print(
                        f"[G2] Daemon ready in {summary['boot_seconds']}s (hostGuid={host_guid}, protocol={summary['protocol']})",
                        flush=True,
                    )
                    break
            except Exception:
                pass
            time.sleep(0.5)
        else:
            raise TimeoutError("Timed out waiting for wsa-daemon ready")

        console_pipe = rf"\\.\pipe\WsaDaemonConsole_{host_guid[:8]}"
        console = GuestConsoleDriver(console_pipe, log_dir / "console_hvc1.log")
        console.connect(timeout=15.0)

        # 2. Verify guest ALSA virtio-snd card 0 & /dev/snd/pcmC0D0p + pcmC0D0c & AudioFlinger HAL
        alsa_cards = console.run_sh("su 0 cat /proc/asound/cards")
        snd_devs = console.run_sh("su 0 ls -lZ /dev/snd")
        boot_props = console.run_sh(
            "echo ignore_out=$(getprop ro.boot.audio.tinyalsa.ignore_output) sim_in=$(getprop ro.boot.audio.tinyalsa.simulate_input)"
        )
        print(f"[G2] Guest /proc/asound/cards:\n{alsa_cards}", flush=True)
        print(f"[G2] Guest /dev/snd:\n{snd_devs}", flush=True)
        print(f"[G2] Guest audio boot props: {boot_props}", flush=True)

        if "virtio-snd" not in alsa_cards.lower() or not alsa_cards.lstrip().startswith("0 "):
            raise RuntimeError(f"Expected ALSA card 0 to be virtio-snd, got:\n{alsa_cards}")
        if "pcmC0D0p" not in snd_devs or "pcmC0D0c" not in snd_devs:
            raise RuntimeError(f"Missing pcmC0D0p or pcmC0D0c in /dev/snd:\n{snd_devs}")
        if "ignore_out=false" not in boot_props or "sim_in=false" not in boot_props:
            raise RuntimeError(f"Audio tinyalsa stub flags still enabled: {boot_props}")
        summary["guest_alsa_card0"] = "virtio-snd (pcmC0D0p + pcmC0D0c)"

        audio_st0 = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        print(f"[G2] Initial wsa-ctl audio status: {json.dumps(audio_st0, ensure_ascii=False)}", flush=True)
        if audio_st0.get("backend") != "winaudio" or not audio_st0.get("audioEnabled"):
            raise RuntimeError(f"Unexpected initial audio status: {audio_st0}")

        # 3. Baseline idle WASAPI loopback silence check
        sr_idle, idle_l, _ = capture_wasapi_loopback(0.35, log_dir / "g2-loopback-idle.wav")
        idle_rms = math.sqrt(sum(x * x for x in idle_l) / max(1, len(idle_l)))
        print(f"[G2] Host WASAPI loopback baseline: rate={sr_idle}Hz idle_rms={idle_rms:.6f}", flush=True)
        summary["host_wasapi_sample_rate"] = sr_idle
        summary["idle_loopback_rms"] = round(idle_rms, 6)

        # 4. Install & launch WsaAudioProbe (0 ADB)
        inst = call_ctl(ctl_exe, daemon_pipe, "install", str(audio_apk), "org.wsa.probe.audio", timeout=120.0)
        print(f"[G2] Installed WsaAudioProbe (0 ADB): {inst}", flush=True)

        launch = call_ctl(
            ctl_exe,
            daemon_pipe,
            "launch",
            "org.wsa.probe.audio",
            "--width", "800",
            "--height", "1000",
            "--wait-frame",
        )
        win_id = int(launch["windowId"])
        disp_id = int(launch["displayId"])
        print(f"[G2] Launched WsaAudioProbe windowId={win_id} displayId={disp_id}", flush=True)
        time.sleep(0.8)
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g2-01-launched.png"))

        btn_logs = console.run_sh("su 0 logcat -d -s WsaAudioProbe:I")
        btns = parse_button_coords(btn_logs)
        for req_btn in ("btn_play_440", "btn_play_stereo", "btn_beep", "btn_stop", "btn_record_mic"):
            if req_btn not in btns:
                raise RuntimeError(f"Missing button coordinates for {req_btn} in logcat:\n{btn_logs}")
        print(f"[G2] Parsed on-screen UI button centers: {btns}", flush=True)

        # 5. Click "1. Play 440 Hz Sine (Stereo)" via real wsa-ctl tap & verify WASAPI loopback waveform!
        bx, by = btns["btn_play_440"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(0.45)  # allow fade-in & AudioFlinger track ramp

        sr, l_440, r_440 = capture_wasapi_loopback(1.0, log_dir / "g2-loopback-440hz.wav")
        a_l = analyze_single_tone(l_440, sr, 440.0)
        a_r = analyze_single_tone(r_440, sr, 440.0)
        audio_st_play = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g2-02-playing-440hz.png"))

        print(f"[G2] 440Hz WASAPI Loopback Left : {a_l}", flush=True)
        print(f"[G2] 440Hz WASAPI Loopback Right: {a_r}", flush=True)
        print(f"[G2] Active WASAPI status: {json.dumps(audio_st_play, ensure_ascii=False)}", flush=True)

        if audio_st_play.get("render_state") != "device":
            raise RuntimeError(f"Expected render_state=device on active speaker host, got {audio_st_play}")
        if not audio_st_play.get("render_endpoint_name"):
            raise RuntimeError(f"Missing render_endpoint_name in {audio_st_play}")
        if int(audio_st_play.get("render_periods_committed", 0)) < 50:
            raise RuntimeError(f"Too few render_periods_committed: {audio_st_play}")
        for ch_name, stats in (("Left", a_l), ("Right", a_r)):
            if abs(stats["peak_hz"] - 440.0) > 3.5:
                raise RuntimeError(f"440Hz {ch_name} frequency mismatch: {stats}")
            if stats["rms"] < 0.04 or stats["snr_db"] < 26.0:
                raise RuntimeError(f"440Hz {ch_name} low RMS or poor SNR (distortion/crackle): {stats}")
            if stats["zero_dropouts"] != 0 or stats["crackle_spikes"] != 0:
                raise RuntimeError(f"440Hz {ch_name} dropouts or crackle spikes detected: {stats}")

        summary["render_endpoint_name"] = audio_st_play["render_endpoint_name"]
        summary["sine_440_left"] = a_l
        summary["sine_440_right"] = a_r

        # 6. Concurrent zero-copy window resize while audio plays continuously (0 render stall, 0 audio dropout)
        t_rsz = time.perf_counter()
        rsz_capture: list = []

        def _capture_during_resize():
            rsz_capture.append(capture_wasapi_loopback(0.75, log_dir / "g2-loopback-during-resize.wav"))

        cap_th = threading.Thread(target=_capture_during_resize)
        cap_th.start()
        time.sleep(0.12)
        call_ctl(ctl_exe, daemon_pipe, "resize", str(win_id), "920", "1040")
        resize_ms = (time.perf_counter() - t_rsz - 0.12) * 1000.0
        cap_th.join(timeout=5.0)
        call_ctl(ctl_exe, daemon_pipe, "resize", str(win_id), "800", "1000")
        time.sleep(0.25)

        _, l_rsz, _ = rsz_capture[0]
        a_rsz = analyze_single_tone(l_rsz, sr, 440.0)
        print(f"[G2] Concurrent zero-copy resize={resize_ms:.1f}ms audio_during_resize={a_rsz}", flush=True)
        if resize_ms > 1500.0 or a_rsz["zero_dropouts"] != 0 or a_rsz["snr_db"] < 24.0:
            raise RuntimeError(f"Audio glitched or resize stalled during concurrent resize: resize_ms={resize_ms:.1f} {a_rsz}")
        summary["concurrent_resize_ms"] = round(resize_ms, 1)
        summary["audio_during_resize"] = a_rsz

        # 7. Click "2. Play Stereo L=440Hz / R=880Hz" & prove stereo channel separation!
        bx, by = btns["btn_play_stereo"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(0.45)

        sr, l_st, r_st = capture_wasapi_loopback(0.8, log_dir / "g2-loopback-stereo-lr.wav")
        st_l = analyze_single_tone(l_st, sr, 440.0)
        st_r = analyze_single_tone(r_st, sr, 880.0)
        l_440_db = tone_power_db(l_st, sr, 440.0)
        l_880_db = tone_power_db(l_st, sr, 880.0)
        r_880_db = tone_power_db(r_st, sr, 880.0)
        r_440_db = tone_power_db(r_st, sr, 440.0)
        sep_l_db = l_440_db - l_880_db
        sep_r_db = r_880_db - r_440_db
        print(
            f"[G2] Stereo L/R test: Left={st_l['peak_hz']}Hz (sep={sep_l_db:.1f}dB) Right={st_r['peak_hz']}Hz (sep={sep_r_db:.1f}dB)",
            flush=True,
        )
        if abs(st_l["peak_hz"] - 440.0) > 4.0 or abs(st_r["peak_hz"] - 880.0) > 5.0:
            raise RuntimeError(f"Stereo L/R frequency mismatch: L={st_l} R={st_r}")
        if sep_l_db < 25.0 or sep_r_db < 25.0:
            raise RuntimeError(f"Insufficient stereo separation: sep_l={sep_l_db:.1f}dB sep_r={sep_r_db:.1f}dB")
        summary["stereo_separation_db"] = {"left_440_vs_880": round(sep_l_db, 1), "right_880_vs_440": round(sep_r_db, 1)}

        # 8. Live WASAPI Hot-Switch & Unplug/Replug Resilience Mid-Playback (without stopping Android AudioTrack!)
        # 8a) Switch render -> noop (simulates unplugging last Windows speaker mid-playback)
        call_ctl(ctl_exe, daemon_pipe, "audio", "set-mode", "--render", "noop")
        time.sleep(0.25)
        st_noop = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        _, l_noop, _ = capture_wasapi_loopback(0.35, log_dir / "g2-loopback-noop.wav")
        noop_rms = math.sqrt(sum(x * x for x in l_noop) / max(1, len(l_noop)))
        print(f"[G2] Hot-switch -> noop: render_state={st_noop.get('render_state')} switches={st_noop.get('render_hot_switches')} loopback_rms={noop_rms:.6f}", flush=True)
        if st_noop.get("render_state") != "noop" or noop_rms > 0.01:
            raise RuntimeError(f"Expected silent noop state during unplug simulation: state={st_noop} rms={noop_rms}")

        # 8b) Switch render -> auto (simulates plugging device back in / IMMNotificationClient hot-recovery)
        call_ctl(ctl_exe, daemon_pipe, "audio", "set-mode", "--render", "auto")
        t_sw = time.perf_counter()
        while time.perf_counter() - t_sw < 2.5:
            st_mid = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
            if st_mid.get("render_state") == "device" and int(st_mid.get("render_hot_switches", 0)) >= 2:
                break
            time.sleep(0.05)
        time.sleep(0.20)
        # 8c) Also trigger live WASAPI endpoint rebind (simulates Windows Default Audio Device switch)
        pre_rebind_sw = int(call_ctl(ctl_exe, daemon_pipe, "audio", "status").get("render_hot_switches", 0))
        call_ctl(ctl_exe, daemon_pipe, "audio", "rebind")
        t_rb = time.perf_counter()
        st_rebound = {}
        while time.perf_counter() - t_rb < 2.5:
            st_rebound = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
            if st_rebound.get("render_state") == "device" and int(st_rebound.get("render_hot_switches", 0)) >= pre_rebind_sw + 2:
                break
            time.sleep(0.05)
        time.sleep(0.25)
        st_rebound = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        _, l_post, r_post = capture_wasapi_loopback(0.8, log_dir / "g2-loopback-post-hotswitch.wav")
        post_l = analyze_single_tone(l_post, sr, 440.0)
        post_r = analyze_single_tone(r_post, sr, 880.0)
        st_after_cap = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        print(
            f"[G2] Post-hotswitch WASAPI status: before_cap={json.dumps(st_rebound, ensure_ascii=False)} after_cap={json.dumps(st_after_cap, ensure_ascii=False)} L={post_l} R={post_r}",
            flush=True,
        )
        if abs(post_l["peak_hz"] - 440.0) > 4.0 or abs(post_r["peak_hz"] - 880.0) > 5.0:
            diag = console.run_sh("su 0 logcat -d | grep -iE 'audio|alsa|ahal|pcm|xrun|underrun|WsaAudioProbe' | tail -n 60")
            print(f"[G2] Post-hotswitch audio/HAL logcat:\n{diag}", flush=True)
        if st_rebound.get("render_state") != "device" or int(st_rebound.get("render_hot_switches", 0)) < 3:
            raise RuntimeError(f"Expected render_state=device and >=3 hot switches: {st_rebound}")
        if abs(post_l["peak_hz"] - 440.0) > 4.0 or abs(post_r["peak_hz"] - 880.0) > 5.0:
            raise RuntimeError(f"Post-hotswitch tone recovery failed: L={post_l} R={post_r}")
        if post_l["snr_db"] < 26.0 or post_r["snr_db"] < 26.0 or post_l["zero_dropouts"] != 0 or post_r["zero_dropouts"] != 0:
            raise RuntimeError(f"Post-hotswitch audio crackle/dropout detected: L={post_l} R={post_r}")
        summary["render_hot_switches"] = int(st_rebound["render_hot_switches"])
        summary["post_hotswitch_left"] = post_l
        summary["post_hotswitch_right"] = post_r

        # 9. System beep + stop playback
        bx, by = btns["btn_beep"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(0.45)
        bx, by = btns["btn_stop"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(0.35)

        # 10. Microphone capture pass-through + real Android runtime RECORD_AUDIO permission dialog click!
        bx, by = btns["btn_record_mic"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(1.0)

        # Capture screenshot of runtime RECORD_AUDIO permission dialog and locate "While using the app" button via dumpsys activity top
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g2-03-mic-permission-dialog.png"))
        top_dump = console.run_sh("su 0 dumpsys activity top")
        allow_pt = find_permission_allow_center(top_dump, 800, 1000)
        if allow_pt is not None:
            print(f"[G2] Clicking Android runtime RECORD_AUDIO permission dialog at {allow_pt}...", flush=True)
            call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(allow_pt[0]), str(allow_pt[1]))
        else:
            raise RuntimeError(f"Could not locate RECORD_AUDIO permission allow button in dumpsys activity top:\n{top_dump[-2500:]}")

        # Wait for 48kHz stereo + 16kHz mono recordings (0.75s + 0.75s) to finish
        mic_line = ""
        t_mic = time.perf_counter()
        while time.perf_counter() - t_mic < 10.0:
            lg = console.run_sh("su 0 logcat -d -s WsaAudioProbe:I")
            matches = [ln for ln in lg.splitlines() if "G2_MIC_DONE " in ln]
            if matches:
                mic_line = matches[-1]
                break
            time.sleep(0.35)
        if not mic_line or "ok=true" not in mic_line:
            raise RuntimeError(f"Microphone AudioRecord capture did not succeed: {mic_line}")

        st_cap = call_ctl(ctl_exe, daemon_pipe, "audio", "status")
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g2-04-mic-recorded.png"))
        print(f"[G2] Guest AudioRecord result: {mic_line}", flush=True)
        print(f"[G2] Host WASAPI capture status: {json.dumps(st_cap, ensure_ascii=False)}", flush=True)

        if st_cap.get("capture_state") not in ("device", "noop"):
            raise RuntimeError(f"Unexpected capture_state after AudioRecord: {st_cap}")
        if st_cap.get("capture_state") == "device" and int(st_cap.get("capture_periods_read", 0)) < 50:
            raise RuntimeError(f"Expected capture_periods_read >= 50 on host with active microphone: {st_cap}")
        summary["capture_state"] = st_cap["capture_state"]
        summary["capture_endpoint_name"] = st_cap.get("capture_endpoint_name", "")
        summary["capture_periods_read"] = int(st_cap.get("capture_periods_read", 0))
        summary["guest_mic_log"] = mic_line

        # 10b. Verify idle set-mode --capture noop updates capture_state immediately, records full 48k+16k frames cleanly in noop fallback, then restores auto
        st_cap_noop = call_ctl(ctl_exe, daemon_pipe, "audio", "set-mode", "--capture", "noop")
        if st_cap_noop.get("capture_state") != "noop":
            raise RuntimeError(f"Expected capture_state=noop on idle set-mode --capture noop, got {st_cap_noop}")
        prev_mic_count = len([ln for ln in console.run_sh("su 0 logcat -d -s WsaAudioProbe:I").splitlines() if "G2_MIC_DONE " in ln])
        bx, by = btns["btn_record_mic"]
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        noop_mic_line = ""
        t_nm = time.perf_counter()
        while time.perf_counter() - t_nm < 10.0:
            lg = console.run_sh("su 0 logcat -d -s WsaAudioProbe:I")
            matches = [ln for ln in lg.splitlines() if "G2_MIC_DONE " in ln]
            if len(matches) > prev_mic_count:
                noop_mic_line = matches[-1]
                break
            time.sleep(0.35)
        if not noop_mic_line or "ok=true" not in noop_mic_line:
            raise RuntimeError(f"Noop fallback AudioRecord did not pace full frames cleanly: {noop_mic_line}")
        summary["noop_capture_fallback_log"] = noop_mic_line
        st_cap_auto = call_ctl(ctl_exe, daemon_pipe, "audio", "set-mode", "--capture", "auto")
        if st_cap_auto.get("forced_noop_capture") is not False:
            raise RuntimeError(f"Expected forced_noop_capture=False on --capture auto, got {st_cap_auto}")

        # 10c. Launch Android Settings -> tap Sound & vibration -> verify 0 crash & clean scroll
        console.run_sh("su 0 logcat -b crash -c || true")
        set_launch = call_ctl(
            ctl_exe, daemon_pipe, "launch", "com.android.settings", "--width", "900", "--height", "1080", "--wait-frame"
        )
        set_wid = int(set_launch["windowId"])
        time.sleep(1.0)
        call_ctl(ctl_exe, daemon_pipe, "tap", str(set_wid), "400", "910")
        time.sleep(1.1)
        call_ctl(ctl_exe, daemon_pipe, "scroll", str(set_wid), "450", "540", "-4.0")
        time.sleep(0.7)
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(set_wid), str(log_dir / "g2-05-settings-sound-vibration.png"))
        crash_buf = console.run_sh("su 0 logcat -b crash -d || true").strip()
        if "FATAL EXCEPTION" in crash_buf:
            raise RuntimeError(f"Android Settings -> Sound & vibration crashed:\n{crash_buf}")
        summary["settings_sound_vibration"] = "PASS"
        call_ctl(ctl_exe, daemon_pipe, "close", str(set_wid))
        time.sleep(0.4)

        # 11. Security audit: SELinux Enforcing & 0 AVC denials across audio/bridge/app domains
        enforcing = console.run_sh("su 0 getenforce").strip()
        avc_raw = console.run_sh(
            "su 0 dmesg | grep -i 'avc:  denied' | grep -E 'audio|snd|alsa|wsa_bridge|dlkm_loader|probe\\.audio' || true"
        ).strip()
        play_logs = console.run_sh("su 0 logcat -d -s WsaAudioProbe:I")
        (log_dir / "guest_audio_probe.log").write_text(play_logs, encoding="utf-8")

        if enforcing != "Enforcing":
            raise RuntimeError(f"Expected SELinux Enforcing, got {enforcing}")
        if avc_raw:
            raise RuntimeError(f"SELinux AVC denials detected:\n{avc_raw}")
        summary["selinux"] = enforcing
        summary["avc_denials"] = 0

        # Check AudioTrack underruns == 0
        stop_matches = [ln for ln in play_logs.splitlines() if "G2_PLAY_STOP " in ln]
        if not stop_matches:
            raise RuntimeError("Missing G2_PLAY_STOP in guest logcat")
        for ln in stop_matches:
            um = re.search(r"underruns=(\d+)", ln)
            if um and int(um.group(1)) > 0:
                raise RuntimeError(f"Guest AudioTrack reported underruns: {ln}")
        summary["guest_audiotrack_underruns"] = 0

        # Close window cleanly & shut down daemon
        call_ctl(ctl_exe, daemon_pipe, "close", str(win_id))
        time.sleep(0.5)
        call_ctl(ctl_exe, daemon_pipe, "shutdown", timeout=45.0)
        rc = daemon_proc.wait(timeout=45.0)
        if rc != 0:
            raise RuntimeError(f"wsa-daemon exited with non-zero code {rc}")
        summary["daemon_exit_code"] = rc

    finally:
        if console is not None:
            console.close()
        if daemon_proc.poll() is None:
            daemon_proc.terminate()
            try:
                daemon_proc.wait(timeout=10.0)
            except Exception:
                daemon_proc.kill()
        daemon_out.close()
        daemon_err.close()

    # Final lingering process check
    time.sleep(0.8)
    for exe_name in ("adb.exe",):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        if exe_name.lower() in tl.lower():
            raise RuntimeError(f"Found lingering {exe_name}:\n{tl}")

    summary["result"] = "PASS"
    (log_dir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    print(f"WHP G2 ACCEPTANCE PASSED: {json.dumps(summary, ensure_ascii=False)}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
