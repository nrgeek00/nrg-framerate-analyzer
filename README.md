# NRG Framerate Analyzer for OBS Studio

**A native OBS Studio video filter that measures the *real* frame rate of a video source and draws it on screen — no game hooks, no injected overlays, no vendor software.**

![License](https://img.shields.io/badge/license-GPL--2.0-blue.svg)
![OBS Studio](https://img.shields.io/badge/OBS%20Studio-33.0.3%2B-302E31.svg)
![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux-lightgrey.svg)
![Version](https://img.shields.io/badge/version-0.9.5-informational.svg)

NRG Framerate Analyzer analyzes the pixels that actually arrive on a video source and derives the true frame cadence from them. That makes it work where conventional counters cannot: **consoles through a capture card**, retro hardware, NDI feeds, window captures, or any source whose frames are delivered rather than rendered by a game engine.

Because the measurement is based on frame *content*, a 30 fps game delivered inside a 60 Hz signal is correctly reported as 30 fps — duplicate frames are detected and excluded.

<!-- Screenshot placeholder: add docs/images/preview.png and uncomment the line below.
<p align="center"><img src="docs/images/preview.png" alt="NRG Framerate Analyzer in OBS Studio" width="760"></p>
-->

---

## Table of contents

- [Features](#features)
- [Requirements](#requirements)
- [Installation](#installation)
- [Building from source](#building-from-source)
- [Usage](#usage)
- [Settings overview](#settings-overview)
- [How it works](#how-it-works)
- [Performance](#performance)
- [Troubleshooting](#troubleshooting)
- [Roadmap](#roadmap)
- [Contributing](#contributing)
- [License](#license)

## Features

### Measurement

- **Real frame rate** derived from frame content, not from engine counters or display refresh.
- **Duplicate-frame detection** — a 30 fps game inside a 60 Hz signal reads 30, not 60.
- **Frame time** in milliseconds, with an EMA-smoothed FPS and a windowed FPS side by side.
- **New / duplicate / tear counters** for the whole session.
- **Screen-tear detection** — a new frame whose changes are confined to a narrow horizontal band is counted as a tear.
- **Noise-tolerant sampling** — a configurable luma threshold plus a changed-sample ratio keeps analog capture noise from inflating the reading.

### Overlay

- Native Qt-rendered text: any system font, size, bold/italic, custom colors.
- Independent **background opacity** for the text panel and each graph (0–100%).
- Nine anchor positions per surface plus pixel offsets.
- Toggle each text line independently: FPS, window FPS + frametime, changed-pixel ratio, counters.

### Graphs

- **Framerate graph** — fixed axis (30/60/120/240 fps), labelled gridlines, live value in the corner.
- **Frametime graph** — millisecond axis in three divisions with two-decimal labels.
- **Independent configuration** for each graph: width, height, position, offset, line color, background opacity, axis maximum and history length.
- **Vertical second gridlines** on the framerate graph, every 30 or 60 frames, anchored to the newest sample — one line per second at that frame rate.
- **Framerate history** selectable in frames: 30 / 60 / 90 / 120 / 240.
- Sizes up to 3840 × 2160 px; everything is rendered at native resolution and scaled as a sprite.

### Engineering

- Single self-contained DLL, no external runtime dependencies beyond OBS and Qt.
- Sampling grid instead of full-frame processing — negligible CPU cost.
- Settings grouped into collapsible sections and persisted per filter instance.
- Pure C++ analysis core (`frame-analyzer.hpp`) with no libobs dependency, unit-testable with synthetic frames.

## Requirements

| Component | Requirement |
|-----------|-------------|
| OBS Studio | **33.0.3** or newer (built and verified against 33.0.3) |
| OS | Windows 10/11 x64 — tested. macOS and Linux are supported by the build system but have not been validated. |
| Source | Any video source with a stable cadence: capture card, NDI, window/display capture, media source |

The filter processes the frames delivered by OBS; it does not hook into games or graphics APIs.

## Installation

1. Download `nrg-framerate-analyzer.dll` from the [Releases](../../releases) page.
2. Copy it into the OBS plugin directory:
   - Windows: `C:\Program Files\obs-studio\obs-plugins\64bit\`
   - macOS: `~/Library/Application Support/obs-studio/plugins/` (bundle layout)
   - Linux: `~/.config/obs-studio/plugins/`
3. Restart OBS Studio.
4. Right-click your video source → **Filters** → **+** → **NRG Framerate Analyzer**.

> The plugin ships as a **video filter**. Apply it to the source you want to measure — typically the capture-card source, not the scene.

## Building from source

The project uses the [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) CMake scaffolding.

**Prerequisites**

- CMake 3.28+
- Visual Studio 2022 (Windows) / Xcode 16 (macOS) / build-essential + ninja (Linux)
- Network access on the first configure — OBS sources and pre-built dependencies are downloaded automatically into `.deps/`

```bash
git clone https://github.com/nrgeek00/nrg-framerate-analyzer.git
cd nrg-framerate-analyzer

# Windows
cmake --preset windows-x64
cmake --build --preset windows-x64

# macOS
cmake --preset macos
cmake --build --preset macos

# Linux
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
```

The plugin binary is written to `build_x64/Release/nrg-framerate-analyzer.dll` (Windows) or the equivalent preset build directory.

Detailed notes, including the CI workflows and packaging, are in [docs/BUILDING.md](docs/BUILDING.md).

## Usage

Add the filter to a source and the overlay appears in the program view. Default layout: text in the top-left corner, a 1800×150 framerate graph across the bottom-left, and a 900×150 frametime graph 180 px above it.

The text panel shows up to four lines:

| Line | Example | Meaning |
|------|---------|---------|
| FPS | `FPS 59.9` | EMA-smoothed measured frame rate |
| Window | `win 59.8 \| 16.7 ms` | Frames per second over the last update interval, and the last frame time |
| Changed | `chg 12.34%` | Fraction of sampled pixels that changed on the last new frame |
| Counters | `new 1234 \| dup 56 \| tear 2` | New frames, duplicates and detected tears since the filter was created |

Each line can be hidden independently, and the whole panel can be positioned in any of the nine anchors with a pixel offset.

## Settings overview

All options live in the filter properties dialog, grouped into collapsible sections:

| Section | Highlights |
|---------|-----------|
| **Detection** | Sensitivity, pixel threshold, sampling step, update interval, reliability check |
| **Text overlay** | Font, colors, background opacity, position, offsets, per-line visibility |
| **Framerate (FPS) graph** | Show/hide, history length (30–240 frames), size, color, opacity, position, axis max, second gridlines |
| **Frametime graph** | Show/hide, history length (30–600 frames), size, color, opacity, position, axis max |
| **Tearing** | Tear detection toggle and band threshold |

The complete reference — every key, default, range and effect — is in [docs/SETTINGS.md](docs/SETTINGS.md).

## How it works

1. OBS hands every decoded frame to the filter.
2. Luma is extracted for the source's pixel format and sampled on a fixed grid (`sample_step`).
3. Each sample is compared with the previous frame; a sample counts as changed when its luma delta reaches `pixel_threshold`.
4. If the fraction of changed samples exceeds `sensitivity`, the frame is **new**; otherwise it is a **duplicate**.
5. FPS is an exponential moving average over new frames; frame time is the interval between consecutive new frames.
6. A new frame whose changes are confined to a narrow horizontal band increments the **tear** counter.
7. One sample per frame is appended to the graph history; the graphs are painted with QPainter into an RGBA image, uploaded to a texture and drawn as sprites at ~30 Hz.

A deeper explanation, including why a changed-pixel *ratio* beats a mean-difference metric on noisy capture chains, is in [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md).

## Performance

The analyzer touches a sampled grid rather than the full frame. With the defaults (`sample_step = 3`) a 1920×1080 NV12 frame is inspected at roughly 1/9 of its pixels, and only the luma plane is read. The overlay repaints at ~30 Hz regardless of source frame rate. On a typical desktop the filter stays well below 1% of a single core.

## Troubleshooting

| Symptom | Likely cause | Fix |
|---------|--------------|-----|
| `measuring...` never changes | Source is paused, black, or perfectly static | Use a source with moving content |
| A 30 fps game reads 60 | Capture noise crosses the pixel threshold | Raise **Pixel threshold** to 2–4, or lower **Sensitivity** |
| Reading fluctuates | Too-short update interval for the content | Increase **Update interval** to 3–5 s |
| Overlay is clipped at the edge | Anchor plus offset pushes it out of frame | Reduce the offset or change the anchor |
| Graph shows a flat line at the top | Value exceeds the axis maximum | Raise **Axis max** for that graph |
| Filter missing after restart | DLL in the wrong folder or blocked | Verify the path and that OBS is 64-bit |

## Roadmap

- Automatic sensitivity tuning from observed noise.
- Pulldown / repeated-frame pattern detection (3:2, 2:2).
- Dropped-frame estimation from cadence deviation.
- Optional CSV logging of frame-time series.

Ideas and bug reports are welcome via issues.

## Contributing

Build instructions, code style and the pull-request checklist are in [CONTRIBUTING.md](CONTRIBUTING.md). Security reports: see [SECURITY.md](SECURITY.md).

## License

GNU General Public License v2.0 — see [LICENSE](LICENSE). The plugin links against libobs, which is GPL-2.0.

## Acknowledgements

- [OBS Studio](https://obsproject.com/) and the libobs API.
- [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) for the build scaffolding and CI workflows.
