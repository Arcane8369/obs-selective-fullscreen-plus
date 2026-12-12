<h1 align="center">OBS Selective Fullscreen+</h1>

<p align="center">
  <b>A monitor-sized capture source that shows only the apps you choose — including windows that OBS's own capture refuses to see.</b><br>
  Everything else is true transparency. No chroma key, no cropping, no scene juggling.
</p>

> English | [简体中文](README.zh_CN.md)

---

## About this fork

This is a modified fork of [bogenpirat/obs-selective-fullscreen](https://github.com/bogenpirat/obs-selective-fullscreen).
The compositing engine, layout model and rendering path are the upstream author's work; this fork adds things upstream
deliberately leaves out. Full credit and GPL-2.0 obligations are described under [Credits](#credits).

**What is different from upstream:**

| | Upstream | This fork |
|---|---|---|
| Source name | Selective Fullscreen | **Selective Fullscreen+** |
| Source id | `selective_fullscreen` | `selective_fullscreen_plus` |
| Bundle folder | `obs-selective-fullscreen` | `obs-selective-fullscreen-plus` |
| Windows with `WS_EX_TOOLWINDOW` | skipped entirely | **optional** — see *Include tool windows* |
| Built against | OBS 31.1.1 | **OBS 33.0.1** (API used is stable across 30+) |
| Build system | obs-plugintemplate bootstrap (downloads deps) | **out-of-tree** — links against your installed OBS |
| Per-session frame diagnostic | — | **first frame size + non-black ratio** in the log |
| Audio capture | — | **per-application**, with a per-app switch |

Because the source id differs, both plugins can be installed side by side and appear as two separate sources in
OBS. Nothing upstream does is changed for existing users.

## What it does

The source's canvas is exactly the size of one of your monitors. Instead of showing the whole desktop, it composites
**only the windows belonging to applications you select** (by executable name, e.g. `notepad.exe`) — at their real
on-screen positions, with their real z-order, moving and resizing live exactly as they do on your desktop. Every pixel
not covered by a selected window is fully transparent.

```
        Your desktop                      This source's output
┌───────────────────────────┐      ┌───────────────────────────┐
│ ┌────────┐  ┌───────────┐ │      │ ┌────────┐                │
│ │ Notepad│  │  Discord  │ │      │ │ Notepad│    (alpha)     │
│ └────────┘  └─────┬─────┘ │  →   │ └────────┘                │
│    ┌──────────────┴──┐    │      │    ┌─────────────────┐    │
│    │      Game       │    │      │    │      Game       │    │
│    └─────────────────┘    │      │    └─────────────────┘    │
└───────────────────────────┘      └───────────────────────────┘
     (selected: notepad.exe, game.exe — Discord isn't shown)
```

Each selected window is captured **individually** with [`Windows.Graphics.Capture`](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture),
so a selected window stays fully visible in the capture even while an unselected window covers it on the real desktop.

### Feature highlights

- 🖥️ **Monitor-sized canvas** with a fully transparent background (real alpha channel)
- 🎯 **Select apps, not windows** — every window of a selected process is captured, including ones the app opens later
- 🔎 **Optional window-title filter** per entry (`chrome.exe|My Stream`) — pick one browser window out of many
- 🪟 **Tool window support** *(new)* — see below
- 🪟 **Faithful desktop behavior** — position, size, movement and stacking order mirror your desktop 1:1
- 🖱️ **Cursor capture** that only appears while the cursor is over a selected window
- 🟡 **No yellow capture border** on Windows 11
- ⏸️ **Zero cost while hidden** — capture sessions and window scanning shut down when the source isn't visible

### Why "Include tool windows" exists

Some applications host their UI in a separate top-level window that carries `WS_EX_TOOLWINDOW`. Windows treats such
windows as auxiliary chrome: they are excluded from Alt-Tab, and — this is the part that matters here — they are
filtered out by OBS's own window enumeration (`check_window_valid()` in `libobs/util/windows/window-helpers.c`).
The result is a window you can see on screen but cannot select in any capture source.

Typical example: a game shipping its web-based UI (announcements, login, in-game events) in a helper process that
creates a `Qt…ToolSaveBits` window titled `UIPlatform`.

Enabling **Include tool windows** relaxes exactly that one filter. Nothing else changes: invisible windows, child
windows and zero-size windows are still rejected, and the option is **off by default**, so default behaviour is
identical to upstream.

## Compatibility

| Requirement | Supported |
|---|---|
| OS | Windows 10 2004 (build 19041) or later; **Windows 11 recommended** |
| OBS Studio | **33.0.1** (developed and verified against it; source API is stable across 30+) |
| Renderer | Direct3D 11 (OBS's default on Windows; OpenGL is not supported) |
| Architecture | x64 |

### Known limitations

- **Windows 10:** the OS draws a yellow border around each captured window (a Windows 11 API removes it).
- **Elevated apps:** windows of processes running as administrator can only be captured if OBS runs elevated.
- **DRM-protected windows** (`SetWindowDisplayAffinity`) capture black — same as every capture tool.
- **UWP apps** are hosted by `ApplicationFrameHost.exe`; select that executable to capture them.
- Captures are capped at 32 simultaneous windows.
- **Tool windows may surprise you:** with the option on and a whole game process selected, the game's *other* tool
  windows become eligible too. Narrow the selection with `exe|title` if something unwanted appears.
- **Audio is captured per process**: windows of the same process cannot be separated, so the `exe|title` filter does not apply to audio.

## Installation

Download the archive from [Releases](https://github.com/Arcane8369/obs-selective-fullscreen-plus/releases) — the
current release is an **unstable pre-release** — and extract it into OBS's plugin search path, then restart OBS:

```
C:\ProgramData\obs-studio\plugins\
└── obs-selective-fullscreen-plus\
    ├── bin\64bit\obs-selective-fullscreen-plus.dll
    └── data\locale\{en-US,zh-CN}.ini
```

`bin\64bit\` is the classic layout used by official OBS plugin packages: the loader looks there first, so older
OBS versions work too. Putting the DLL straight into the plugin's root is the newer, less compatible variant.

Portable OBS uses `<OBS>\plugins\obs-selective-fullscreen-plus\` with the same layout, which is also what
`cmake --install` produces.

Verify it loaded via **Help → Log Files → View Current Log**:

```
[obs-selective-fullscreen-plus] plugin loaded successfully (version 0.3.0)
```

Uninstalling is just deleting that one folder — no registry entries, no services, no drivers.

## Usage & configuration

Add **Sources → + → Selective Fullscreen+**, then configure:

| Option | Default | Description |
|---|---|---|
| **Monitor** | Primary | The display to mirror. The source's dimensions are exactly this monitor's resolution; only windows intersecting it are drawn. Monitors are identified by stable device IDs, so the selection survives display re-arrangement. |
| **Applications** | *(empty)* | Editable list of executable names, one per entry (e.g. `notepad.exe`), case-insensitive. Entries persist while the app isn't running — its windows appear the moment it starts. Append `\|text` to only capture windows whose **title** contains the text, e.g. `chrome.exe\|My Stream`. |
| **Add running application** | — | Dropdown listing every executable that currently owns a visible window. |
| **Include tool windows** | **Off** | *(new)* Also match top-level windows marked `WS_EX_TOOLWINDOW`. The dropdown above is repopulated immediately when you toggle this, so processes that only own such a window become selectable without reopening properties. |
| **Match full executable path** | Off | Entries must be full paths instead of file names. Entries containing `\` are always compared as paths. |
| **Capture cursor** | On | Includes the cursor while it hovers a selected window. |
| **Pause capture while the source is hidden** | On | Shuts down capture sessions and window scanning while the source isn't shown anywhere. |
| **Fit layout to canvas (keep window pixel size)** | Off | Report the source at canvas size and remap window positions proportionally while keeping native pixel size. Reveals the three options below. |
| **Shrink windows larger than the canvas** | On | In the mode above: scale oversized windows down instead of clipping them. |
| **Target width / height** | 0 (auto) | In the mode above: the canvas size to map into; `0` = OBS base resolution. |
| **Capture audio** | **Off** | *(new)* Capture the sound of the selected applications. Windows only offers per-process loopback, so the unit is an **application**, not a window: every window of one process shares a single audio stream. |
| **Audio from** | All selected apps | *(new)* `All selected applications` / `Only these applications` / `All except these`; combined with the list below it expresses which apps are audible. |
| **Audio applications** | *(empty)* | *(new)* One application per line, same syntax as above. **The `\|title` part is ignored here** — audio is captured per process, so a single window cannot be filtered out. |
| **Add running application** | — | *(new)* Lists every process that owns a visible window; picking one appends it to the audio list above. |
| **Copy applications from the list above** | — | *(new)* Fills the audio list with the video list in one click; delete the rows you want silent. |

### Example: a game plus its web UI overlay

```
endfield.exe                    → the game itself
platformprocess.exe|UIPlatform  → its web UI (announcement / login / events)
```

With **Include tool windows** on, the overlay lands exactly where it sits on your desktop — on top of the game
window, in the correct z-order — so you get "game + UI" in a single source, with the rest of the desktop fully
transparent. No manual positioning, no second source to align.

**Tip:** put a Color Source behind this source to confirm the transparency.

## Building from source

The build is **out-of-tree**: it links against the OBS you already have installed, and needs no dependency downloads.

### Requirements

- **Visual Studio 2022 or newer** with *Desktop development with C++*
- **CMake ≥ 3.28**
- **Windows SDK** providing the C++/WinRT headers (`cppwinrt\winrt\base.h`), e.g. 10.0.26100
- **OBS Studio 33.0.1 installed** — `obs.dll` is used to generate the import library
- **OBS Studio 33.0.1 sources** — for the libobs headers (must match the installed version):

```powershell
git clone --depth 1 --branch 33.0.1 https://github.com/obsproject/obs-studio.git _deps/obs-studio-33.0.1
```

### Build steps

```powershell
git clone https://github.com/Arcane8369/obs-selective-fullscreen-plus.git
cd obs-selective-fullscreen

cmake --preset release                # generates obs.lib from your obs.dll
cmake --build build/release --config Release
cmake --install build/release --config Release --prefix "C:/ProgramData"
```

If OBS or its sources live elsewhere, pass them explicitly:

```powershell
cmake --preset release -DOBS_INSTALL_DIR="D:/.../OBS Studio" -DOBS_SOURCE_DIR="D:/.../obs-studio-33.0.1"
```

`cmake/FindOBS.cmake` looks for `OBS_SOURCE_DIR` in the environment, then `_deps/`, then a sibling project folder.
The import library is produced by `tools/gen-import-lib.ps1` from `dumpbin /exports obs.dll` — OBS ships no `.lib`.

The plugin is linked with a **static CRT (`/MT`)** so it never depends on a specific `vcruntime140.dll`.

To produce a distributable archive:

```powershell
powershell -ExecutionPolicy Bypass -File tools/package-release.ps1 -Version 0.3.0-unstable.2
```

The zip lands in `release/` and unpacks to the `bin\64bit` + `data\locale` layout shown above.

### Tests

Standalone helpers, none of which require OBS or a game:

```powershell
cmake --build build/release --config Release --target enum-test
cmake --build build/release --config Release --target tool-window-fixture
cmake --build build/release --config Release --target window-probe
```

| Tool | Purpose |
|---|---|
| `enum-test.exe` | Creates one normal and one `WS_EX_TOOLWINDOW` window, asserts that only the option changes what is matched |
| `tool-window-fixture.exe` | Hosts a real tool window with a checkerboard pattern for end-to-end tests |
| `window-probe.exe "UIPlatform"` | Prints HWND / class / process / ExStyle / rect of matching windows |
| `tests/make-test-scene.py` | Generates a portable-mode scene collection for this source |

## How it works

1. A tracker enumerates top-level windows every frame (`EnumWindows`, which yields z-order), resolves their owning
   process image (`QueryFullProcessImageNameW`, cached), and keeps the set matching your selection. A window whose
   title stops matching vanishes from the canvas immediately, but its capture session stays warm for a few seconds.
2. Each matched window gets its own `Windows.Graphics.Capture` session on OBS's D3D11 device; frames are copied
   straight into OBS textures — windows are captured whole even when occluded or moved off-screen.
3. On render, the textures are drawn bottom-to-top at each window's DWM frame position
   (`DWMWA_EXTENDED_FRAME_BOUNDS`), premultiplied-alpha-blended onto the transparent monitor-sized canvas, cropped
   by invisible resize borders and clipped to the monitor.
4. **Diagnostics (new):** the first frame of every capture session is read back once and sampled, logging
   `first frame: 1921x1081, non-black 74.25%`. That separates "the session was created" from "the window is
   actually painting" — a DRM-protected or never-redrawn window logs a clearly marked all-black frame instead.

## Status

| Item | State |
|---|---|
| **`0.3.0-unstable.1`** | ✅ first release (pre-release): tool window support |
| **`0.4.0-unstable.1`** | ✅ per-application audio capture |
| Tool window support | ✅ implemented and verified against a real game UI window |
| OBS 33.0.1 build | ✅ implemented (out-of-tree, static CRT) |
| Per-session frame diagnostic | ✅ implemented |
| Chinese localization | ✅ added |
| Audio capture (process loopback, per-app switch) | ✅ implemented, verified with a real waveform |
| Long-run stability (hours, handle/memory growth) | ⬜ not measured |

The design for audio is written down in [`docs/plan-toolwindow-audio.md`](docs/plan-toolwindow-audio.md):
one `IAudioClient` per selected process, drained by a single thread into per-session ring buffers, summed on a
10 ms cadence and pushed to OBS as one stream — because a source that spans several processes cannot let several
threads write to it independently.

## Credits

This project is a fork of **[bogenpirat/obs-selective-fullscreen](https://github.com/bogenpirat/obs-selective-fullscreen)**
by **Julian**, which remains the origin of the compositing architecture, the window tracker and the WGC capture
wrapper. Those files keep their original copyright headers.

Modifications in this fork (tool window support, build system, diagnostics, localization, audio capture) are
made by **Arcane** and are released under the same license.

## License

[GPL-2.0-or-later](LICENSE) — see [LICENSE](LICENSE) for the full text. Because this is a derivative of GPL-2.0 code,
the same license applies to the whole plugin.

## A note on AI-assisted development

**Most of the code added in this fork was written by AI, and the commits were produced and reviewed by AI as well.**
There was no line-by-line human code review. Human involvement consisted of setting the requirements, making the
design decisions, and verifying results on real hardware.

The claims in this README that are backed by measurements have their raw logs under `docs/evidence/` — you can check
them yourself. No guarantee is made regarding code quality, compatibility or stability, and you use this project at
your own risk. Please test before relying on it for a live broadcast.
