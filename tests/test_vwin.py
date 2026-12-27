"""Tests run the stand-in ``grabber.exe``.

It refuses to start unless the shim is loaded and only exercises the groups of calls
that the test has shimmed, so a failing test cannot touch the real pointer or focus.
"""
import ctypes
import json
import subprocess
import sys
import time
from ctypes import wintypes as wt
from pathlib import Path

import pytest

import vwin

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="Windows only")

GRABBER = Path(__file__).parent / "bin" / "grabber.exe"
needs_build = pytest.mark.skipif(not (GRABBER.is_file() and vwin.dll_path().is_file()),
                                 reason="run build.bat first")
user32 = ctypes.windll.user32 if sys.platform == "win32" else None


def real_clip():
    rc = wt.RECT()
    user32.GetClipCursor(ctypes.byref(rc))
    return rc.left, rc.top, rc.right, rc.bottom


def foreground_pid():
    pid = wt.DWORD()
    user32.GetWindowThreadProcessId(wt.HWND(user32.GetForegroundWindow()), ctypes.byref(pid))
    return pid.value


def run(tmp_path, flags, ms=800):
    report = tmp_path / "report.json"
    clip_before = real_clip()
    with vwin.launch(GRABBER, [report, ms, flags], allow=["grabber.exe"], flags=flags) as proc:
        deadline = time.monotonic() + 20
        while proc.poll() is None and time.monotonic() < deadline:
            assert foreground_pid() != proc.pid, "the program took the real foreground"
            assert real_clip() == clip_before, "the real pointer was confined"
            time.sleep(0.001)
        code = proc.poll()
        stats = proc.stats()
    assert code == 0, f"grabber exited with {code}"
    return json.loads(report.read_text()), stats


def test_allow_list_is_required(tmp_path):
    for allow in ([], "grabber.exe", ["something_else.exe"], None):
        with pytest.raises(vwin.VwinError):
            vwin.launch(GRABBER, [tmp_path / "r", 100, 0], allow=allow)
    assert not (tmp_path / "r").exists()


@needs_build
def test_pointer_calls_never_reach_the_real_pointer(tmp_path):
    report, stats = run(tmp_path, vwin.POINTER)
    assert report["sets"] > 20
    assert stats["hooks_failed"] == 0 and stats["hooks_installed"] >= 9
    assert stats["set_pos_blocked"] == report["sets"] + 1          # + the clamp probe
    assert stats["clip_blocked"] == report["clips"]
    # The program reads back exactly what it set, by either way of reading.
    assert report["reads_matched"] == report["sets"]
    assert report["info_matched"] == report["sets"]
    assert report["clip_matched"] == report["clips"]
    assert report["clamp_ok"] == 1, "a confined virtual pointer must stay in its rectangle"
    assert stats["virtual_pointer"] == (45, 45)
    assert stats["virtual_clip"] == (40, 40, 50, 50)
    assert stats["show_cursor_blocked"] == report["sets"]


@needs_build
def test_window_stays_active(tmp_path):
    report, stats = run(tmp_path, vwin.POINTER | vwin.KEEP_ACTIVE)
    assert report["activate_msgs"] >= 2, "the window was never told it is active"
    assert report["activateapp_on"] >= 1 and report["setfocus_msgs"] >= 1
    assert report["deactivate_msgs"] == 0 and report["killfocus_msgs"] == 0
    assert report["activateapp_off"] == 0
    assert report["minimized_seen"] == 0, "'active but minimized' must arrive as plainly active"
    assert report["active"] == 1
    assert stats["deactivations_swallowed"] >= 3
    assert stats["windows_adopted"] == 1
    assert stats["main_hwnd"] == 0, "the window is gone, so it must be forgotten"


@needs_build
def test_without_keep_active_the_window_hears_the_truth(tmp_path):
    report, _ = run(tmp_path, vwin.POINTER)
    assert report["deactivate_msgs"] == 1 and report["minimized_seen"] == 1
    assert report["activateapp_off"] == 1 and report["killfocus_msgs"] == 1
    assert report["active"] == 0


@needs_build
def test_focus_is_virtual(tmp_path):
    report, stats = run(tmp_path, vwin.DEFAULT)
    assert report["fg_is_me"] > report["fg_asked"] * 0.8
    assert report["capture_ok"] == 1 and report["focus_ok"] == 1
    assert stats["focus_faked"] >= report["fg_is_me"]
    assert stats["focus_blocked"] >= 11                 # 5 focus calls, 6 ways of showing a window


@needs_build
def test_grabber_refuses_to_run_unshimmed(tmp_path):
    done = subprocess.run([str(GRABBER), str(tmp_path / "r"), "100", "7"], timeout=10)
    assert done.returncode == 3 and not (tmp_path / "r").exists()


# ---- frames ------------------------------------------------------------------------------

PRESENTER = Path(__file__).parent / "bin" / "presenter.exe"
needs_presenter = pytest.mark.skipif(not (PRESENTER.is_file() and vwin.dll_path().is_file()),
                                     reason="run build.bat first")
COLOUR = (40, 150, 220)


def present(mode, flags=vwin.FRAMES, ms=6000):
    return vwin.launch(PRESENTER, [ms, mode, *COLOUR], allow=["presenter.exe"], flags=flags)


def pixels(frame):
    rgb = frame.rgb()
    assert len(rgb) == frame.width * frame.height * 3
    return {tuple(rgb[i:i + 3]) for i in range(0, len(rgb), 3 * 97)}


@needs_presenter
@pytest.mark.parametrize("mode", [0, 1, 2], ids=["blt", "flip", "msaa"])
def test_frames_of_a_hidden_window(mode):
    """The presenter's window is never shown, so nothing could capture it from the screen."""
    with present(mode) as proc:
        f = proc.session.frame(timeout=10, alive=lambda: proc.poll() is None)
        assert (f.width, f.height) == (256, 192) and f.format == 87
        assert pixels(f) == {COLOUR}
        later = proc.session.frame(timeout=10)
        assert later.number > f.number
        st = proc.stats()
        assert st["frames"]["hooked"] and st["frame_captures"] >= 2 and st["frame_presents"] >= st["frame_captures"]


@needs_presenter
def test_frames_follow_a_resize():
    with present(3, ms=3000) as proc:
        first = proc.session.frame(timeout=10)
        assert (first.width, first.height) == (256, 192)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            f = proc.session.frame(timeout=10)
            if f.width == 320:
                break
        assert (f.width, f.height) == (320, 200) and pixels(f) == {COLOUR}


@needs_presenter
def test_connect_reads_frames_of_a_running_program():
    with present(0) as proc:
        proc.session.frame(timeout=10)
        with vwin.connect(proc.pid) as other:
            assert other.flags & vwin.FRAMES
            assert pixels(other.frame(timeout=10)) == {COLOUR}
        assert proc.poll() is None                       # closing the other session left it alone


@needs_presenter
def test_frame_needs_the_flag_and_a_live_program():
    with present(0, flags=vwin.KEEP_ACTIVE) as proc:
        with pytest.raises(vwin.VwinError, match="without vwin.FRAMES"):
            proc.session.frame(timeout=2)
    with present(0, ms=300) as proc:
        proc.wait(10)
        with pytest.raises(vwin.VwinError, match="ended|no frame"):
            proc.session.frame(timeout=3, alive=lambda: proc.poll() is None)
    with pytest.raises(vwin.VwinError, match="not running under vwin"):
        vwin.connect(4)


def test_rgb_conversion():
    bgra = bytes([1, 2, 3, 255, 4, 5, 6, 255, 0, 0])               # one row of two pixels, padded
    f = vwin.Frame(2, 1, 10, 87, bgra, 0)
    assert f.rgb() == bytes([3, 2, 1, 6, 5, 4])
    assert vwin.Frame(2, 1, 8, 28, bgra[:8], 0).rgb() == bytes([1, 2, 3, 4, 5, 6])
    with pytest.raises(vwin.VwinError, match="format 10"):
        vwin.Frame(1, 1, 8, 10, bytes(8), 0).rgb()
