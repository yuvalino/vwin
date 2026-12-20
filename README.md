<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/yuvalino/vwin/main/media/logo.png" />
  <img alt="vwin" src="https://raw.githubusercontent.com/yuvalino/vwin/main/media/logo.png" width="96" height="96" />
</picture>

# vwin

**Run a Windows program in a virtual window environment - it believes it is in front and owns the mouse, while your real pointer and focus are never touched.**

Drive a game engine's viewer in the background, capture it, and keep working on the same desktop.

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/platform-Windows%20x64-0078D6.svg)](#platforms)

</div>

## What's vwin?

Some programs only behave when they think they are the active window: they stop streaming
textures, throttle their frame rate or skip work in the background. The same programs, once
active, grab the mouse: they recentre the pointer many times a second and confine it to
their window. On a desktop you are also using, you get to pick one: a program that
misbehaves, or a mouse you cannot use.

vwin removes the choice. It gives the program a private, virtual copy of the things it
fights over:

**A virtual pointer.** Moving, confining, hiding or restyling the pointer acts on a private
pointer. The program reads back exactly what it set, so it sees no surprise movement, and
the real pointer stays where your hand left it.

**A window that is always active.** The program's windows are told they are active and
never hear otherwise, including "active but minimized".

**A virtual focus.** "Who has the focus, who is in front, who has the mouse?" is answered
with the program's own window. Its attempts to take the real focus, the foreground or the
mouse capture succeed only virtually.

## Getting Started

```
pip install vwin
```

```python
import vwin

with vwin.launch(exe, args, cwd=folder, allow=["MyViewer.exe"]) as proc:
    ...                      # drive it, capture its window
    print(proc.stats())      # what was blocked so far
```

`allow` is required: vwin refuses any program whose file name is not in the list.

Already creating the process yourself? Create it suspended, call
`vwin.attach(process_handle, allow=[...])`, then resume it.

Pick what to virtualise with `flags`:

| Flag | The program can no longer... |
|---|---|
| `vwin.POINTER` | move, confine, hide or restyle the real pointer |
| `vwin.KEEP_ACTIVE` | find out that its window stopped being active |
| `vwin.FOCUS` | see who really has the focus, or take the focus, foreground or mouse capture |

`vwin.DEFAULT` is all three.

`stats()` returns the counters the program has run up so far:

```python
{'hooks_installed': 23, 'hooks_failed': 0,
 'set_pos_blocked': 2609, 'clip_blocked': 0, 'get_pos_faked': 1304,
 'show_cursor_blocked': 3, 'focus_blocked': 3, 'focus_faked': 976,
 'deactivations_swallowed': 1, 'activations_sent': 1, 'windows_adopted': 1, ...}
```

## How it works

`launch` creates the process suspended, loads `vwin64.dll` into it and resumes it, so the
hooks are in place before the program runs a single instruction. If the DLL cannot be
loaded, or any hook fails to install, the program is killed without ever having run.

Inside the process the DLL replaces a small set of `user32` functions outright and
subclasses the program's top-level windows. Every replaced function is self-contained (the
original is never called), so there are no trampolines and no disassembler. Counters live
in shared memory, which is what `stats()` reads.

Nothing on disk is changed and nothing outlives the process.

## What's inside

- **`native/vwin.c`** - the DLL: about 400 lines of C, no dependencies.
- **`src/vwin/`** - the Python launcher (`launch`, `attach`, `stats`), pure `ctypes`.
- **`native/grabber.c`** - a stand-in "badly behaved game" for the tests. It hammers the
  pointer and focus calls, and refuses to start unless vwin is loaded.

## Safety

- **Never use it on a program protected by anti-cheat software.** Loading a DLL into a
  process is exactly what anti-cheat looks for, and it can get an account banned.
- The allow-list is checked against the program's real file name before anything is loaded.
- The DLL is inert unless the launcher set it up for that exact process.

## Not covered

- Raw input and DirectInput registration: they only bite while a window is really in front.
- A window that Windows itself brings to the front when it is first shown. Open it without
  activation (`show=4`, the default) or keep it off-screen.
- The pointer position stored inside window messages.
- Drawing while the display is asleep: a program that stops rendering then still does.

## Building from source

You need Visual Studio 2019 or 2022 with the C++ workload.

```
build.bat
```

This writes `src/vwin/bin/vwin64.dll` and `tests/bin/grabber.exe`.

### Tests

```
pip install -e .[dev]
pytest
```

The tests start `grabber.exe` inside vwin and check that every pointer and focus call was
counted as blocked, that the program read back what it set, and that the real pointer
confinement and the real foreground window never changed.

## Platforms

| Platform | Supported |
|---|---|
| Windows 10 / 11, 64-bit programs, 64-bit Python | yes |
| 32-bit programs | no |

## Third-party software

The list of functions and window messages covered, and several edge cases, follow
[ProtoInput](https://github.com/Ilyaki/ProtoInput) by Ilyaki (MIT). No ProtoInput source
is included. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

MIT - see [LICENSE](LICENSE).
