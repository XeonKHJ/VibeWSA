import ctypes
from ctypes import wintypes
import json
import os
import subprocess
import sys
import tempfile
import time

advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)

SAFER_SCOPEID_USER = 2
SAFER_LEVELID_NORMALUSER = 0x20000
SAFER_LEVEL_OPEN = 1
TokenIntegrityLevel = 25
SE_GROUP_INTEGRITY = 0x00000020
SECURITY_MANDATORY_MEDIUM_RID = 0x00002000
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TOKEN_DUPLICATE = 0x0002
TOKEN_QUERY = 0x0008
TOKEN_ASSIGN_PRIMARY = 0x0001
TOKEN_ADJUST_DEFAULT = 0x0080
TOKEN_ADJUST_SESSIONID = 0x0100
MAXIMUM_ALLOWED = 0x02000000
SecurityImpersonation = 2
TokenPrimary = 1
WAIT_OBJECT_0 = 0x00000000
WAIT_TIMEOUT = 0x00000102
CREATE_NO_WINDOW = 0x08000000
HANDLE = wintypes.HANDLE


class SID_IDENTIFIER_AUTHORITY(ctypes.Structure):
    _fields_ = [("Value", ctypes.c_byte * 6)]


class SID_AND_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Sid", ctypes.c_void_p), ("Attributes", wintypes.DWORD)]


class TOKEN_MANDATORY_LABEL(ctypes.Structure):
    _fields_ = [("Label", SID_AND_ATTRIBUTES)]


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("lpReserved", wintypes.LPWSTR),
        ("lpDesktop", wintypes.LPWSTR),
        ("lpTitle", wintypes.LPWSTR),
        ("dwX", wintypes.DWORD),
        ("dwY", wintypes.DWORD),
        ("dwXSize", wintypes.DWORD),
        ("dwYSize", wintypes.DWORD),
        ("dwXCountChars", wintypes.DWORD),
        ("dwYCountChars", wintypes.DWORD),
        ("dwFillAttribute", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("wShowWindow", wintypes.WORD),
        ("cbReserved2", wintypes.WORD),
        ("lpReserved2", ctypes.POINTER(ctypes.c_byte)),
        ("hStdInput", HANDLE),
        ("hStdOutput", HANDLE),
        ("hStdError", HANDLE),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("hProcess", HANDLE),
        ("hThread", HANDLE),
        ("dwProcessId", wintypes.DWORD),
        ("dwThreadId", wintypes.DWORD),
    ]


advapi32.SaferCreateLevel.argtypes = [
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.POINTER(HANDLE), ctypes.c_void_p
]
advapi32.SaferCreateLevel.restype = wintypes.BOOL
advapi32.SaferComputeTokenFromLevel.argtypes = [
    HANDLE, HANDLE, ctypes.POINTER(HANDLE), wintypes.DWORD, ctypes.c_void_p
]
advapi32.SaferComputeTokenFromLevel.restype = wintypes.BOOL
advapi32.SaferCloseLevel.argtypes = [HANDLE]
advapi32.SaferCloseLevel.restype = wintypes.BOOL
advapi32.AllocateAndInitializeSid.argtypes = [
    ctypes.POINTER(SID_IDENTIFIER_AUTHORITY), ctypes.c_byte,
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
    ctypes.POINTER(ctypes.c_void_p)
]
advapi32.AllocateAndInitializeSid.restype = wintypes.BOOL
advapi32.FreeSid.argtypes = [ctypes.c_void_p]
advapi32.GetLengthSid.argtypes = [ctypes.c_void_p]
advapi32.GetLengthSid.restype = wintypes.DWORD
advapi32.SetTokenInformation.argtypes = [HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]
advapi32.SetTokenInformation.restype = wintypes.BOOL
advapi32.CreateProcessAsUserW.argtypes = [
    HANDLE, wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
    wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
    ctypes.POINTER(STARTUPINFOW), ctypes.POINTER(PROCESS_INFORMATION)
]
advapi32.CreateProcessAsUserW.restype = wintypes.BOOL
advapi32.CreateProcessWithTokenW.argtypes = [
    HANDLE, wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPWSTR,
    wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
    ctypes.POINTER(STARTUPINFOW), ctypes.POINTER(PROCESS_INFORMATION)
]
advapi32.CreateProcessWithTokenW.restype = wintypes.BOOL
kernel32.WaitForSingleObject.argtypes = [HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.GetExitCodeProcess.argtypes = [HANDLE, ctypes.POINTER(wintypes.DWORD)]
kernel32.TerminateProcess.argtypes = [HANDLE, wintypes.UINT]
kernel32.TerminateProcess.restype = wintypes.BOOL
kernel32.GetStdHandle.argtypes = [wintypes.DWORD]
kernel32.GetStdHandle.restype = HANDLE
kernel32.CloseHandle.argtypes = [HANDLE]
kernel32.GetCurrentProcess.restype = HANDLE
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = HANDLE
user32.GetShellWindow.argtypes = []
user32.GetShellWindow.restype = wintypes.HWND
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowThreadProcessId.restype = wintypes.DWORD
advapi32.OpenProcessToken.argtypes = [HANDLE, wintypes.DWORD, ctypes.POINTER(HANDLE)]
advapi32.OpenProcessToken.restype = wintypes.BOOL
advapi32.DuplicateTokenEx.argtypes = [
    HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.POINTER(HANDLE)
]
advapi32.DuplicateTokenEx.restype = wintypes.BOOL
advapi32.GetTokenInformation.argtypes = [
    HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)
]
advapi32.GetTokenInformation.restype = wintypes.BOOL


class REASON_CONTEXT(ctypes.Structure):
    _fields_ = [
        ("Version", wintypes.ULONG),
        ("Flags", wintypes.DWORD),
        ("SimpleReasonString", wintypes.LPWSTR),
        ("_union_pad1", ctypes.c_void_p),
        ("_union_pad2", ctypes.c_void_p),
    ]


ES_SYSTEM_REQUIRED = 0x00000001
ES_CONTINUOUS = 0x80000000
POWER_REQUEST_CONTEXT_VERSION = 0
POWER_REQUEST_CONTEXT_SIMPLE_STRING = 0x00000001
PowerRequestSystemRequired = 1
PowerRequestExecutionRequired = 3

kernel32.SetThreadExecutionState.argtypes = [wintypes.DWORD]
kernel32.SetThreadExecutionState.restype = wintypes.DWORD
kernel32.PowerCreateRequest.argtypes = [ctypes.POINTER(REASON_CONTEXT)]
kernel32.PowerCreateRequest.restype = HANDLE
kernel32.PowerSetRequest.argtypes = [HANDLE, ctypes.c_int]
kernel32.PowerSetRequest.restype = wintypes.BOOL
kernel32.PowerClearRequest.argtypes = [HANDLE, ctypes.c_int]
kernel32.PowerClearRequest.restype = wintypes.BOOL


class KeepExecutionAwake:
    """Prevents Windows Modern Standby (S0ix) / sleep from freezing processes while screen is locked/off, without waking the display."""

    def __init__(self) -> None:
        self._handle: HANDLE | None = None
        self._set_types: list[int] = []

    def __enter__(self) -> "KeepExecutionAwake":
        kernel32.SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)
        ctx = REASON_CONTEXT(
            POWER_REQUEST_CONTEXT_VERSION,
            POWER_REQUEST_CONTEXT_SIMPLE_STRING,
            "WSA WHP background verification / execution",
        )
        h = kernel32.PowerCreateRequest(ctypes.byref(ctx))
        if h and h != HANDLE(-1).value:
            self._handle = h
            for req_type in (PowerRequestSystemRequired, PowerRequestExecutionRequired):
                if kernel32.PowerSetRequest(h, req_type):
                    self._set_types.append(req_type)
        return self

    def __exit__(self, exc_type, exc_val, exc_tb) -> None:
        if self._handle:
            for req_type in self._set_types:
                kernel32.PowerClearRequest(self._handle, req_type)
            kernel32.CloseHandle(self._handle)
            self._handle = None
            self._set_types.clear()
        kernel32.SetThreadExecutionState(ES_CONTINUOUS)


def get_token_integrity_rid(h_tok: HANDLE) -> int:
    needed = wintypes.DWORD(0)
    advapi32.GetTokenInformation(h_tok, TokenIntegrityLevel, None, 0, ctypes.byref(needed))
    buf = ctypes.create_string_buffer(needed.value)
    if not advapi32.GetTokenInformation(h_tok, TokenIntegrityLevel, buf, needed, ctypes.byref(needed)):
        raise ctypes.WinError(ctypes.get_last_error())
    tml = ctypes.cast(buf, ctypes.POINTER(TOKEN_MANDATORY_LABEL)).contents
    advapi32.GetSidSubAuthorityCount.argtypes = [ctypes.c_void_p]
    advapi32.GetSidSubAuthorityCount.restype = ctypes.POINTER(ctypes.c_ubyte)
    advapi32.GetSidSubAuthority.argtypes = [ctypes.c_void_p, wintypes.DWORD]
    advapi32.GetSidSubAuthority.restype = ctypes.POINTER(wintypes.DWORD)
    count = advapi32.GetSidSubAuthorityCount(tml.Label.Sid).contents.value
    return advapi32.GetSidSubAuthority(tml.Label.Sid, count - 1).contents.value


def get_current_integrity_rid() -> int:
    h_tok = HANDLE()
    if not advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), TOKEN_QUERY, ctypes.byref(h_tok)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return get_token_integrity_rid(h_tok)
    finally:
        kernel32.CloseHandle(h_tok)


def try_duplicate_shell_medium_token() -> HANDLE | None:
    """Duplicates explorer.exe's genuine UAC Medium-Integrity interactive desktop token when available."""
    hwnd = user32.GetShellWindow()
    if not hwnd:
        return None
    pid = wintypes.DWORD(0)
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    if not pid.value:
        return None
    h_proc = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid.value)
    if not h_proc:
        return None
    try:
        h_shell_tok = HANDLE()
        if not advapi32.OpenProcessToken(
            h_proc, TOKEN_DUPLICATE | TOKEN_QUERY, ctypes.byref(h_shell_tok)
        ):
            return None
        try:
            if get_token_integrity_rid(h_shell_tok) != SECURITY_MANDATORY_MEDIUM_RID:
                return None
            h_dup = HANDLE()
            if not advapi32.DuplicateTokenEx(
                h_shell_tok,
                MAXIMUM_ALLOWED,
                None,
                SecurityImpersonation,
                TokenPrimary,
                ctypes.byref(h_dup),
            ):
                return None
            return h_dup
        finally:
            kernel32.CloseHandle(h_shell_tok)
    finally:
        kernel32.CloseHandle(h_proc)


def create_safer_medium_token() -> HANDLE:
    h_level = HANDLE()
    if not advapi32.SaferCreateLevel(
        SAFER_SCOPEID_USER, SAFER_LEVELID_NORMALUSER, SAFER_LEVEL_OPEN, ctypes.byref(h_level), None
    ):
        raise ctypes.WinError(ctypes.get_last_error())
    h_token = HANDLE()
    try:
        if not advapi32.SaferComputeTokenFromLevel(h_level, None, ctypes.byref(h_token), 0, None):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        advapi32.SaferCloseLevel(h_level)

    auth = SID_IDENTIFIER_AUTHORITY((0, 0, 0, 0, 0, 16))
    p_sid = ctypes.c_void_p()
    if not advapi32.AllocateAndInitializeSid(
        ctypes.byref(auth), 1, SECURITY_MANDATORY_MEDIUM_RID, 0, 0, 0, 0, 0, 0, 0, ctypes.byref(p_sid)
    ):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        tml = TOKEN_MANDATORY_LABEL()
        tml.Label.Sid = p_sid
        tml.Label.Attributes = SE_GROUP_INTEGRITY
        size = ctypes.sizeof(tml) + advapi32.GetLengthSid(p_sid)
        if not advapi32.SetTokenInformation(h_token, TokenIntegrityLevel, ctypes.byref(tml), size):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        advapi32.FreeSid(p_sid)
    return h_token


def kill_process_tree(pid: int, h_process: HANDLE | None = None) -> None:
    if pid > 0:
        subprocess.run(
            ["taskkill.exe", "/F", "/T", "/PID", str(pid)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    if h_process:
        kernel32.TerminateProcess(h_process, 124)


def exec_json_payload(json_path: str) -> int:
    """Runs inside the Medium Integrity token without cmd.exe batch parsing or interactive stdin."""
    with open(json_path, "r", encoding="utf-8") as jf:
        spec = json.load(jf)
    argv = list(spec["argv"])
    cwd = spec["cwd"]
    out_path = spec["out_path"]
    env = dict(os.environ)
    env.setdefault("PYTHONUTF8", "1")
    env.setdefault("PYTHONIOENCODING", "utf-8")

    with KeepExecutionAwake(), open(out_path, "wb") as log_f:
        try:
            proc = subprocess.Popen(
                argv,
                cwd=cwd,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=log_f,
                stderr=subprocess.STDOUT,
            )
            return int(proc.wait())
        except FileNotFoundError:
            # Support Windows shell builtins / PATH extensions (e.g. .cmd/.bat/.ps1) safely via list args
            proc = subprocess.Popen(
                ["cmd.exe", "/d", "/s", "/c", subprocess.list2cmdline(argv)],
                cwd=cwd,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=log_f,
                stderr=subprocess.STDOUT,
            )
            return int(proc.wait())


def flush_log_tail(out_path: str, read_pos: int) -> int:
    try:
        with open(out_path, "rb") as f:
            f.seek(read_pos)
            chunk = f.read()
            if chunk:
                read_pos += len(chunk)
                sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                sys.stdout.flush()
    except OSError:
        pass
    return read_pos


def run_medium(argv: list[str], timeout_sec: float | None = None) -> int:
    with KeepExecutionAwake():
        return _run_medium_inner(argv, timeout_sec=timeout_sec)


def _run_medium_inner(argv: list[str], timeout_sec: float | None = None) -> int:
    cwd = os.getcwd()
    shell_tok = try_duplicate_shell_medium_token()
    if shell_tok is not None:
        # Note: CreateProcessWithTokenW cannot inherit pipe std handles across token boundaries.
        # Pass exact argv via UTF-8 JSON to a direct Python child (0 cmd.exe batch newline/quoting hangs,
        # stdin=DEVNULL) and stream output live with optional process-tree timeout enforcement.
        fd_out, out_path = tempfile.mkstemp(prefix="wsa_med_", suffix=".log")
        os.close(fd_out)
        fd_json, json_path = tempfile.mkstemp(prefix="wsa_med_", suffix=".json")
        os.close(fd_json)
        try:
            with open(json_path, "w", encoding="utf-8") as jf:
                json.dump({"argv": argv, "cwd": cwd, "out_path": out_path}, jf, ensure_ascii=False)
            wrapped = subprocess.list2cmdline(
                [sys.executable, os.path.abspath(__file__), "--_exec-json", json_path]
            )
            si = STARTUPINFOW()
            si.cb = ctypes.sizeof(si)
            si.dwFlags = 0x00000001  # STARTF_USESHOWWINDOW
            si.wShowWindow = 0       # SW_HIDE
            pi = PROCESS_INFORMATION()
            cmd_buf = ctypes.create_unicode_buffer(wrapped)
            ok = advapi32.CreateProcessWithTokenW(
                shell_tok, 0, None, cmd_buf, CREATE_NO_WINDOW, None, cwd, ctypes.byref(si), ctypes.byref(pi)
            )
            kernel32.CloseHandle(shell_tok)
            if ok:
                kernel32.CloseHandle(pi.hThread)
                read_pos = 0
                start_t = time.monotonic()
                timed_out = False
                while True:
                    wait_rc = kernel32.WaitForSingleObject(pi.hProcess, 200)
                    read_pos = flush_log_tail(out_path, read_pos)
                    if wait_rc == WAIT_OBJECT_0:
                        break
                    if timeout_sec is not None and timeout_sec > 0 and (time.monotonic() - start_t) >= timeout_sec:
                        timed_out = True
                        kill_process_tree(int(pi.dwProcessId), pi.hProcess)
                        kernel32.WaitForSingleObject(pi.hProcess, 2000)
                        read_pos = flush_log_tail(out_path, read_pos)
                        break
                code = wintypes.DWORD(0)
                kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(code))
                kernel32.CloseHandle(pi.hProcess)
                if timed_out:
                    print(
                        f"\n[run-as-medium] ERROR: command timed out after {timeout_sec:.1f}s and process tree (PID {pi.dwProcessId}) was terminated.",
                        file=sys.stderr,
                        flush=True,
                    )
                    return 124
                return int(code.value)
        finally:
            for p in (out_path, json_path):
                try:
                    os.remove(p)
                except OSError:
                    pass

    h_token = create_safer_medium_token()
    cmdline = subprocess.list2cmdline(argv)
    devnull_f = open(os.devnull, "rb")
    try:
        import msvcrt
        si = STARTUPINFOW()
        si.cb = ctypes.sizeof(si)
        si.dwFlags = 0x00000100  # STARTF_USESTDHANDLES
        si.hStdInput = HANDLE(msvcrt.get_osfhandle(devnull_f.fileno()))
        si.hStdOutput = kernel32.GetStdHandle(wintypes.DWORD(-11))
        si.hStdError = kernel32.GetStdHandle(wintypes.DWORD(-12))
        pi = PROCESS_INFORMATION()

        cmd_buf = ctypes.create_unicode_buffer(cmdline)
        ok = advapi32.CreateProcessAsUserW(
            h_token, None, cmd_buf, None, None, True, 0, None, cwd, ctypes.byref(si), ctypes.byref(pi)
        )
        if not ok:
            raise ctypes.WinError(ctypes.get_last_error())
        kernel32.CloseHandle(h_token)
        kernel32.CloseHandle(pi.hThread)
        wait_ms = int(timeout_sec * 1000) if (timeout_sec is not None and timeout_sec > 0) else 0xFFFFFFFF
        wait_rc = kernel32.WaitForSingleObject(pi.hProcess, wait_ms)
        if wait_rc == WAIT_TIMEOUT:
            kill_process_tree(int(pi.dwProcessId), pi.hProcess)
            kernel32.CloseHandle(pi.hProcess)
            print(
                f"\n[run-as-medium] ERROR: command timed out after {timeout_sec:.1f}s and process tree (PID {pi.dwProcessId}) was terminated.",
                file=sys.stderr,
                flush=True,
            )
            return 124
        code = wintypes.DWORD(0)
        kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(code))
        kernel32.CloseHandle(pi.hProcess)
        return int(code.value)
    finally:
        devnull_f.close()


def main() -> int:
    args = sys.argv[1:]
    if not args:
        print("usage: run-as-medium.py [--check | [--timeout <sec>] <cmd> [args...]]", file=sys.stderr)
        return 2
    if args[0] == "--_exec-json" and len(args) == 2:
        return exec_json_payload(args[1])
    if args[0] == "--check":
        rid = get_current_integrity_rid()
        label = {0x1000: "Low", 0x2000: "Medium", 0x3000: "High", 0x4000: "System"}.get(rid, f"0x{rid:x}")
        print(f"integrity_rid=0x{rid:x} ({label})")
        return 0 if rid == SECURITY_MANDATORY_MEDIUM_RID else 1

    timeout_sec: float | None = None
    env_timeout = os.environ.get("WSA_RUN_MEDIUM_TIMEOUT_SEC", "").strip()
    if env_timeout:
        timeout_sec = float(env_timeout)

    while args and args[0].startswith("--"):
        if args[0] == "--timeout":
            if len(args) < 3:
                print("usage: run-as-medium.py --timeout <seconds> <cmd> [args...]", file=sys.stderr)
                return 2
            timeout_sec = float(args[1])
            args = args[2:]
        elif args[0].startswith("--timeout="):
            timeout_sec = float(args[0].split("=", 1)[1])
            args = args[1:]
        elif args[0] == "--":
            args = args[1:]
            break
        else:
            break

    if not args:
        print("usage: run-as-medium.py [--timeout <sec>] <cmd> [args...]", file=sys.stderr)
        return 2
    return run_medium(args, timeout_sec=timeout_sec)


if __name__ == "__main__":
    sys.exit(main())
