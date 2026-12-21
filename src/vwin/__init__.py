"""vwin: run a Windows program in a virtual window environment.

The program believes it is the active window and that it controls the mouse
pointer, while the real pointer and the real foreground window are never
touched.  A small DLL is loaded into the program before it starts running;
nothing on disk is changed and nothing outlives the program.

    import vwin
    proc = vwin.launch(exe, args, cwd=folder, allow=["MyViewer.exe"])
    proc.stats()      # what was blocked so far
    proc.wait()

With ``flags=vwin.DEFAULT | vwin.FRAMES`` the frames a Direct3D 11 program presents
can be read too, also while the display is off: ``proc.session.frame()``.

``allow`` is required: vwin refuses any program whose file name is not listed.
Never point it at a program protected by anti-cheat software.
"""
from __future__ import annotations

import ctypes
import os
import subprocess
import sys
import time
from ctypes import wintypes as wt
from pathlib import Path

__all__ = ["POINTER", "KEEP_ACTIVE", "FOCUS", "FRAMES", "DEFAULT", "VwinError", "Session", "Process",
           "Frame", "attach", "connect", "launch", "dll_path"]
__version__ = "0.2.0"

POINTER = 0x1       #: the program cannot move, confine or hide the real pointer
KEEP_ACTIVE = 0x2   #: its windows are told they are active and never told otherwise
FOCUS = 0x4         #: focus questions are answered with its own window; it cannot take the real focus
FRAMES = 0x8        #: the frames it presents through DXGI can be read with :meth:`Session.frame`
DEFAULT = POINTER | KEEP_ACTIVE | FOCUS

_MAGIC = 0x4E495756
_VERSION = 3
_FR_READY, _FR_HOOKED, _FR_SEEN = 0x1, 0x2, 0x4

#: DXGI formats :meth:`Frame.rgb` understands: 8-bit RGBA and BGRA (UNORM, sRGB, typeless)
_RGBA = {27, 28, 29}
_BGRA = {87, 88, 90, 91, 92, 93}


class VwinError(RuntimeError):
    """vwin could not, or refused to, set up the program."""


class _State(ctypes.Structure):
    _fields_ = [
        ("magic", ctypes.c_uint32), ("version", ctypes.c_uint32),
        ("flags", ctypes.c_uint32), ("loaded", ctypes.c_uint32),
        ("hooks_installed", ctypes.c_int32), ("hooks_failed", ctypes.c_int32),
        ("set_pos_blocked", ctypes.c_int32), ("clip_blocked", ctypes.c_int32),
        ("get_pos_faked", ctypes.c_int32), ("show_cursor_blocked", ctypes.c_int32),
        ("deactivations_swallowed", ctypes.c_int32), ("activations_sent", ctypes.c_int32),
        ("windows_adopted", ctypes.c_int32), ("focus_faked", ctypes.c_int32),
        ("focus_blocked", ctypes.c_int32),
        ("virt_set", ctypes.c_int32), ("virt_x", ctypes.c_int32), ("virt_y", ctypes.c_int32),
        ("clip_set", ctypes.c_int32),
        ("clip_l", ctypes.c_int32), ("clip_t", ctypes.c_int32),
        ("clip_r", ctypes.c_int32), ("clip_b", ctypes.c_int32),
        ("main_hwnd", ctypes.c_uint64),
        ("frames_state", ctypes.c_uint32), ("frames_error", ctypes.c_uint32),
        ("frame_request", ctypes.c_int32), ("frame_served", ctypes.c_int32), ("frame_seq", ctypes.c_int32),
        ("frame_gen", ctypes.c_uint32), ("frame_capacity", ctypes.c_uint32),
        ("frame_width", ctypes.c_uint32), ("frame_height", ctypes.c_uint32),
        ("frame_stride", ctypes.c_uint32), ("frame_format", ctypes.c_uint32),
        ("frame_capture_error", ctypes.c_uint32), ("frame_capture_us", ctypes.c_uint32),
        ("frame_captures", ctypes.c_uint32), ("frame_presents", ctypes.c_uint32),
        ("frame_swap_chains", ctypes.c_uint32),
        ("frame_number", ctypes.c_uint64),
    ]


class Frame:
    """One frame the program presented: ``data`` holds ``height`` rows of ``stride`` bytes, top
    row first, in the DXGI format ``format`` (87/91: BGRA, 28/29: RGBA, as the program drew it)."""

    __slots__ = ("width", "height", "stride", "format", "data", "number")

    def __init__(self, width, height, stride, format, data, number):
        self.width, self.height, self.stride, self.format = width, height, stride, format
        self.data, self.number = data, number

    def rgb(self) -> bytes:
        """The pixels as tightly packed 8-bit RGB rows."""
        w, h = self.width, self.height
        if self.format not in _RGBA | _BGRA:
            raise VwinError(f"frames in DXGI format {self.format} cannot be converted to RGB")
        rows = self.data if self.stride == w * 4 else b"".join(
            self.data[y * self.stride:y * self.stride + w * 4] for y in range(h))
        out = bytearray(w * h * 3)
        r, b = (0, 2) if self.format in _RGBA else (2, 0)
        out[0::3], out[1::3], out[2::3] = rows[r::4], rows[1::4], rows[b::4]
        return bytes(out)

    def __repr__(self):
        return f"Frame({self.width}x{self.height}, format {self.format}, number {self.number})"


_COUNTERS = ("hooks_installed", "hooks_failed", "set_pos_blocked", "clip_blocked",
             "get_pos_faked", "show_cursor_blocked", "deactivations_swallowed",
             "activations_sent", "windows_adopted", "focus_faked", "focus_blocked",
             "frame_presents", "frame_captures", "frame_swap_chains")


def dll_path() -> Path:
    """Where the shim DLL is (``VWIN_DLL`` overrides the packaged one)."""
    return Path(os.environ.get("VWIN_DLL") or Path(__file__).parent / "bin" / "vwin64.dll")


if sys.platform == "win32":
    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class _STARTUPINFOW(ctypes.Structure):
        _fields_ = [("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR),
                    ("lpTitle", wt.LPWSTR), ("dwX", wt.DWORD), ("dwY", wt.DWORD),
                    ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD), ("dwXCountChars", wt.DWORD),
                    ("dwYCountChars", wt.DWORD), ("dwFillAttribute", wt.DWORD),
                    ("dwFlags", wt.DWORD), ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD),
                    ("lpReserved2", ctypes.c_void_p), ("hStdInput", wt.HANDLE),
                    ("hStdOutput", wt.HANDLE), ("hStdError", wt.HANDLE)]

    class _PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE),
                    ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD)]

    def _proto(name, restype, *argtypes):
        fn = getattr(_k32, name)
        fn.restype, fn.argtypes = restype, argtypes
        return fn

    _CreateProcessW = _proto("CreateProcessW", wt.BOOL, wt.LPCWSTR, wt.LPWSTR, ctypes.c_void_p,
                             ctypes.c_void_p, wt.BOOL, wt.DWORD, ctypes.c_void_p, wt.LPCWSTR,
                             ctypes.POINTER(_STARTUPINFOW), ctypes.POINTER(_PROCESS_INFORMATION))
    _CreateFileMappingW = _proto("CreateFileMappingW", wt.HANDLE, wt.HANDLE, ctypes.c_void_p,
                                 wt.DWORD, wt.DWORD, wt.DWORD, wt.LPCWSTR)
    _MapViewOfFile = _proto("MapViewOfFile", ctypes.c_void_p, wt.HANDLE, wt.DWORD, wt.DWORD,
                            wt.DWORD, ctypes.c_size_t)
    _OpenFileMappingW = _proto("OpenFileMappingW", wt.HANDLE, wt.DWORD, wt.BOOL, wt.LPCWSTR)
    _OpenEventW = _proto("OpenEventW", wt.HANDLE, wt.DWORD, wt.BOOL, wt.LPCWSTR)
    _UnmapViewOfFile = _proto("UnmapViewOfFile", wt.BOOL, ctypes.c_void_p)
    _CloseHandle = _proto("CloseHandle", wt.BOOL, wt.HANDLE)
    _VirtualAllocEx = _proto("VirtualAllocEx", ctypes.c_void_p, wt.HANDLE, ctypes.c_void_p,
                             ctypes.c_size_t, wt.DWORD, wt.DWORD)
    _VirtualFreeEx = _proto("VirtualFreeEx", wt.BOOL, wt.HANDLE, ctypes.c_void_p,
                            ctypes.c_size_t, wt.DWORD)
    _WriteProcessMemory = _proto("WriteProcessMemory", wt.BOOL, wt.HANDLE, ctypes.c_void_p,
                                 ctypes.c_void_p, ctypes.c_size_t,
                                 ctypes.POINTER(ctypes.c_size_t))
    _CreateRemoteThread = _proto("CreateRemoteThread", wt.HANDLE, wt.HANDLE, ctypes.c_void_p,
                                 ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, wt.DWORD,
                                 ctypes.POINTER(wt.DWORD))
    _WaitForSingleObject = _proto("WaitForSingleObject", wt.DWORD, wt.HANDLE, wt.DWORD)
    _GetExitCodeProcess = _proto("GetExitCodeProcess", wt.BOOL, wt.HANDLE,
                                 ctypes.POINTER(wt.DWORD))
    _TerminateProcess = _proto("TerminateProcess", wt.BOOL, wt.HANDLE, wt.UINT)
    _ResumeThread = _proto("ResumeThread", wt.DWORD, wt.HANDLE)
    _GetModuleHandleW = _proto("GetModuleHandleW", wt.HMODULE, wt.LPCWSTR)
    _GetProcAddress = _proto("GetProcAddress", ctypes.c_void_p, wt.HMODULE, ctypes.c_char_p)
    _QueryFullProcessImageNameW = _proto("QueryFullProcessImageNameW", wt.BOOL, wt.HANDLE,
                                         wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD))
    _GetProcessId = _proto("GetProcessId", wt.DWORD, wt.HANDLE)
    _IsWow64Process = _proto("IsWow64Process", wt.BOOL, wt.HANDLE, ctypes.POINTER(wt.BOOL))


def _fail(what: str) -> VwinError:
    return VwinError(f"{what}: {ctypes.WinError(ctypes.get_last_error())}")


def _image_name(handle) -> str:
    buf = ctypes.create_unicode_buffer(1024)
    size = wt.DWORD(len(buf))
    if not _QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size)):
        raise _fail("cannot read the program's file name")
    return buf.value


def _check_allowed(path: str, allow) -> None:
    if isinstance(allow, (str, bytes)) or not allow:
        raise VwinError("allow must be a non-empty list of program file names")
    name = Path(path).name.lower()
    if name not in {str(a).lower() for a in allow}:
        raise VwinError(f"{Path(path).name} is not in the allow list {list(allow)}")


class Session:
    """The virtual environment of one program: its settings, what was blocked, and its frames."""

    def __init__(self, pid: int, mapping, view, flags: int):
        self.pid = pid
        self.flags = flags
        self._mapping = mapping
        self._view = view
        self._last: dict | None = None
        self._event = None
        self._pix = None            # (generation, mapping, view)

    def _state(self) -> _State:
        if not self._view:
            raise VwinError("the session is closed")
        return _State.from_address(self._view)

    def stats(self) -> dict:
        """Counters kept by the shim (the last known values once closed)."""
        if not self._view:
            return dict(self._last or {})
        st = _State.from_address(self._view)
        out = {name: getattr(st, name) for name in _COUNTERS}
        out["loaded"] = bool(st.loaded)
        out["flags"] = st.flags
        out["main_hwnd"] = st.main_hwnd
        out["virtual_pointer"] = (st.virt_x, st.virt_y) if st.virt_set else None
        out["virtual_clip"] = ((st.clip_l, st.clip_t, st.clip_r, st.clip_b)
                               if st.clip_set else None)
        if st.flags & FRAMES:
            out["frames"] = {"hooked": bool(st.frames_state & _FR_HOOKED),
                             "presenting": bool(st.frames_state & _FR_SEEN),
                             "setup_error": st.frames_error, "capture_error": st.frame_capture_error,
                             "capture_us": st.frame_capture_us,
                             "size": (st.frame_width, st.frame_height) if st.frame_captures else None,
                             "format": st.frame_format if st.frame_captures else None}
        self._last = out
        return dict(out)

    def frame(self, timeout: float = 10.0, fresh: int = 2, alive=None) -> Frame:
        """The next frame the program presents, copied before it reaches the screen.

        Works while the window is hidden, covered or off-screen and while the display is off.
        ``fresh`` frames are asked for one after another; with the default 2 the frame
        returned was drawn entirely after this call started.  ``alive`` (a callable) is
        asked while waiting, so a program that died is noticed before ``timeout``.
        """
        st = self._state()
        if not st.flags & FRAMES:
            raise VwinError("this session was started without vwin.FRAMES")
        if not st.frames_state & _FR_HOOKED:
            raise VwinError(f"frames are not available: setup error {st.frames_error:#010x}"
                            if st.frames_state & _FR_READY else "frames are still being set up")
        if self._event is None:
            self._event = _OpenEventW(0x00100000, False, f"Local\\vwin-frame-{self.pid}") or 0
        end = _now() + timeout
        for _ in range(max(1, int(fresh))):
            st.frame_request = (st.frame_request + 1) & 0x7FFFFFFF
            want = st.frame_request
            while st.frame_served != want:
                left = end - _now()
                if left <= 0:
                    raise VwinError(self._why_no_frame(st, timeout))
                if alive is not None and not alive():
                    raise VwinError("the program ended while a frame was awaited")
                if self._event:
                    _WaitForSingleObject(self._event, int(min(left, 0.25) * 1000) + 1)
                else:
                    _sleep(0.002)
        for _ in range(100):
            seq = st.frame_seq
            if seq & 1:
                _sleep(0.001)
                continue
            w, h, stride, fmt, gen, number = (st.frame_width, st.frame_height, st.frame_stride,
                                              st.frame_format, st.frame_gen, st.frame_number)
            view = self._pixels(gen)
            data = ctypes.string_at(view, stride * h)
            if st.frame_seq == seq:
                return Frame(w, h, stride, fmt, data, number)
        raise VwinError("the frame kept changing while it was read")

    def _why_no_frame(self, st, timeout) -> str:
        if not st.frames_state & _FR_SEEN:
            return f"no frame within {timeout:g} s: the program has not presented anything yet"
        if st.frame_capture_error:
            return f"no frame within {timeout:g} s: copying failed ({st.frame_capture_error:#010x})"
        return f"no frame within {timeout:g} s ({st.frame_presents} presented so far)"

    def _pixels(self, gen: int):
        if self._pix and self._pix[0] == gen:
            return self._pix[2]
        self._close_pixels()
        mapping = _OpenFileMappingW(0x0004, False, f"Local\\vwin-frame-{self.pid}-{gen}")
        if not mapping:
            raise _fail("cannot open the frame memory")
        view = _MapViewOfFile(mapping, 0x0004, 0, 0, 0)
        if not view:
            _CloseHandle(mapping)
            raise _fail("cannot map the frame memory")
        self._pix = (gen, mapping, view)
        return view

    def _close_pixels(self) -> None:
        if self._pix:
            _UnmapViewOfFile(self._pix[2])
            _CloseHandle(self._pix[1])
            self._pix = None

    def close(self) -> None:
        self._close_pixels()
        if self._event:
            _CloseHandle(self._event)
        self._event = None
        if self._view:
            self.stats()
            _UnmapViewOfFile(self._view)
            self._view = None
        if self._mapping:
            _CloseHandle(self._mapping)
            self._mapping = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def _now() -> float:
    return time.monotonic()


def _sleep(seconds: float) -> None:
    time.sleep(seconds)


def connect(pid: int) -> Session:
    """The session of a program already running under vwin (started by any process), to read
    its counters and frames.  Closing it leaves the program alone."""
    if sys.platform != "win32":
        raise VwinError("vwin only works on Windows")
    mapping = _OpenFileMappingW(0x0006, False, f"Local\\vwin-{int(pid)}")
    if not mapping:
        raise _fail(f"process {pid} is not running under vwin")
    view = _MapViewOfFile(mapping, 0x0006, 0, 0, ctypes.sizeof(_State))
    if not view:
        _CloseHandle(mapping)
        raise _fail("cannot map the shared state")
    st = _State.from_address(view)
    if st.magic != _MAGIC or st.version != _VERSION:
        version = st.version
        _UnmapViewOfFile(view)
        _CloseHandle(mapping)
        raise VwinError(f"process {pid} runs another vwin version ({version}, this is {_VERSION})")
    return Session(int(pid), mapping, view, st.flags)


def attach(process_handle, *, allow, flags: int = DEFAULT, dll: str | os.PathLike | None = None,
           timeout: float = 15.0) -> Session:
    """Load the shim into a program that was created suspended and has not run yet.

    ``process_handle`` is a handle with full access, as ``CreateProcess`` returns.  The
    caller resumes the program afterwards.  On failure nothing is resumed or killed:
    the caller decides, and must not let an unshimmed program run by mistake.
    """
    if sys.platform != "win32":
        raise VwinError("vwin only works on Windows")
    if ctypes.sizeof(ctypes.c_void_p) != 8:
        raise VwinError("vwin needs 64-bit Python")
    if not flags & (POINTER | KEEP_ACTIVE | FOCUS | FRAMES):
        raise VwinError("no flags given")
    handle = wt.HANDLE(int(process_handle))
    _check_allowed(_image_name(handle), allow)
    wow = wt.BOOL()
    if _IsWow64Process(handle, ctypes.byref(wow)) and wow.value:
        raise VwinError("the program is 32-bit; only 64-bit programs are supported")
    path = Path(dll) if dll else dll_path()
    if not path.is_file():
        raise VwinError(f"shim DLL not found at {path} (build it with build.bat)")
    pid = _GetProcessId(handle)

    mapping = _CreateFileMappingW(wt.HANDLE(-1), None, 0x04, 0, ctypes.sizeof(_State),
                                  f"Local\\vwin-{pid}")
    if not mapping:
        raise _fail("cannot create the shared state")
    view = _MapViewOfFile(mapping, 0xF001F, 0, 0, ctypes.sizeof(_State))
    if not view:
        _CloseHandle(mapping)
        raise _fail("cannot map the shared state")
    ctypes.memset(view, 0, ctypes.sizeof(_State))
    st = _State.from_address(view)
    st.magic, st.version, st.flags = _MAGIC, _VERSION, flags
    session = Session(pid, mapping, view, flags)

    remote = thread = None
    try:
        text = ctypes.create_unicode_buffer(str(path.resolve()))
        size = ctypes.sizeof(text)
        remote = _VirtualAllocEx(handle, None, size, 0x3000, 0x04)
        if not remote:
            raise _fail("cannot allocate memory in the program")
        if not _WriteProcessMemory(handle, remote, text, size, None):
            raise _fail("cannot write to the program")
        load_library = _GetProcAddress(_GetModuleHandleW("kernel32.dll"), b"LoadLibraryW")
        thread = _CreateRemoteThread(handle, None, 0, load_library, remote, 0, None)
        if not thread:
            raise _fail("cannot start the loader thread")
        if _WaitForSingleObject(thread, int(timeout * 1000)) != 0:
            raise VwinError("the shim did not finish loading in time")
        if not st.loaded:
            raise VwinError("the shim loaded but did not install (wrong DLL build?)")
        if st.hooks_failed:
            raise VwinError(f"{st.hooks_failed} hooks could not be installed")
        if flags & FRAMES:
            # Set up on a thread of the program's own; wait for it while the program is still
            # suspended, so no swap chain can be made before Present is hooked.
            end = _now() + timeout
            while not st.frames_state & _FR_READY:
                if _now() > end:
                    raise VwinError("the frame hook did not finish setting up in time")
                _sleep(0.005)
            if st.frames_error:
                raise VwinError(f"the frame hook could not be set up ({st.frames_error:#010x})")
    except Exception:
        session.close()
        raise
    finally:
        if thread:
            _CloseHandle(thread)
        if remote:
            _VirtualFreeEx(handle, remote, 0, 0x8000)
    return session


class Process:
    """A program started by :func:`launch`."""

    def __init__(self, handle, pid: int, session: Session):
        self.handle = handle
        self.pid = pid
        self.session = session

    def stats(self) -> dict:
        return self.session.stats()

    def poll(self) -> int | None:
        code = wt.DWORD()
        if not self.handle or not _GetExitCodeProcess(self.handle, ctypes.byref(code)):
            return None
        return None if code.value == 259 else code.value

    def wait(self, timeout: float | None = None) -> int | None:
        if self.handle:
            _WaitForSingleObject(self.handle, 0xFFFFFFFF if timeout is None
                                 else int(timeout * 1000))
        return self.poll()

    def kill(self) -> None:
        if self.handle and self.poll() is None:
            _TerminateProcess(self.handle, 1)

    def close(self) -> None:
        self.session.close()
        if self.handle:
            _CloseHandle(self.handle)
            self.handle = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.kill()
        self.close()


def launch(exe, args=(), *, allow, cwd=None, flags: int = DEFAULT, show: int | None = 4,
           dll: str | os.PathLike | None = None) -> Process:
    """Start ``exe`` inside a virtual window environment.

    ``show`` is the ``SW_*`` value for its first window; the default (4) opens it
    without taking the keyboard focus.  If the shim cannot be loaded the program is
    killed before it runs a single instruction.
    """
    if sys.platform != "win32":
        raise VwinError("vwin only works on Windows")
    _check_allowed(str(exe), allow)
    cmd = ctypes.create_unicode_buffer(subprocess.list2cmdline([str(exe), *map(str, args)]))
    si = _STARTUPINFOW()
    si.cb = ctypes.sizeof(si)
    if show is not None:
        si.dwFlags |= 0x1
        si.wShowWindow = show
    pi = _PROCESS_INFORMATION()
    if not _CreateProcessW(str(exe), cmd, None, None, False, 0x4, None,
                           str(cwd) if cwd else None, ctypes.byref(si), ctypes.byref(pi)):
        raise _fail(f"cannot start {exe}")
    try:
        session = attach(pi.hProcess, allow=allow, flags=flags, dll=dll)
    except Exception:
        _TerminateProcess(pi.hProcess, 1)
        _CloseHandle(pi.hThread)
        _CloseHandle(pi.hProcess)
        raise
    _ResumeThread(pi.hThread)
    _CloseHandle(pi.hThread)
    return Process(pi.hProcess, pi.dwProcessId, session)
