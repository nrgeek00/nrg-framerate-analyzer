# Changelog

All notable changes to this project are documented here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.9.12] — 2026-12-13

### Added

- **FPS counter smoothing** — optional EMA averaging for the corner FPS
  readout (FPS counter smoothing slider, 1..10 s, default 1 = off). The
  raw readout is the 1 s window rate, which jumps by 1-2 fps between
  windows because frames land unevenly inside each 1 s bucket (e.g.
  29.76 then 31.43 at a real 30 fps). Values above 1 s average those
  jumps into a stable number; higher = steadier but slower to react to
  real rate changes. The graphs and the log line are unaffected.

## [0.9.11] — 2026-12-12

### Added

- **Separate stats-text refresh rate** — the FPS / ms numbers in the
  corner now repaint at their own rate (Stats text refresh rate, 1..30
  fps, default 4), independent of the graphs. The graphs keep the
  existing Graph refresh rate (10/30/60 fps). Previously one setting
  repainted everything, so at 30 fps the corner numbers flickered too
  fast to read; now each can be tuned separately.

## [0.9.10] — 2026-12-11

### Added

- **"OG Xbox 480p" signal preset** (sensitivity 0.01, pixel threshold 4,
  sample step 8): for original Xbox 480p through an analog capture
  chain. The A/D noise of the analog conversion is far below the 0.01
  threshold (so it is not counted as motion), while real motion still
  passes; the 4/8 sampling keeps the 4K analysis pass light
  (~0.5 ms/frame).

### Tested on (OG Xbox 480p → capture card)

| Game | Actual rate | Readout |
|---|---|---|
| Burnout Paradise | 60 fps | 60 |
| Burnout Paradise (impact time) | 30 fps | 30 |
| Black | 30 fps | 30 |
| Call of Duty: Big Red One | 30 fps | 30 |
| Soulcalibur II | 60 fps | 60 |

- **"Dreamcast VGA" signal preset** (sensitivity 0.02, pixel threshold 4,
  sample step 8): for Dreamcast 480p RGB over the VGA box (31 kHz). The
  analog RGB chain has a lower noise floor than a composite/SCART chain
  but still above a clean HDMI signal, so the threshold sits between the
  OG Xbox preset (0.01) and Modern (0.0005).

### Tested on (Dreamcast VGA → capture card)

| Game | Actual rate | Readout |
|---|---|---|
| Soulcalibur | 60 fps | 60 |
| Sega Rally 2 | 30 fps | 30 |
| Shenmue II | 30 fps | 30 |
| Dead or Alive 2 | 60 fps | 60 |

## [0.9.9] — 2026-12-11

### Added

- **Tooltips on every Detection option** (hover the setting name): what
  the value does, which preset uses it, and what to expect. Covers the
  signal preset, detection threshold, pixel threshold, sampling step,
  update interval, reliability check, field pairing, interpolation
  detection and the interpolation threshold.
- **"Apply preset" button** next to the signal preset combo: re-applies
  the selected preset without closing the dialog. Selecting a preset in
  the combo still applies immediately; this button makes re-applying
  explicit after manual edits flipped the combo back to Custom.
- Preset combo labels now show their exact values, e.g.
  `Modern / PS5 (0.0005 / px 4 / step 8)`.

### Fixed

- **Stats and graph fonts are now fully independent.** The graph caption
  font previously fell back to a 3/4-scale copy of the FPS stats font
  when unset, so changing the stats font size silently resized the graph
  captions too (but not vice versa). The graph font now has its own
  fixed default (Impact 15) and never inherits from the stats font.

## [0.9.8] — 2026-12-10

### Added

- **PS2 preset ("Retro / PS2 (RetroTink)")** — one click applies the
  detection values verified on PS2 through a RetroTink 4K capture chain
  (sensitivity 0.0005, pixel threshold 4, sample step 8). **PS2 support
  is experimental and not guaranteed to be exact**: it read every tested
  title correctly (see the table below), but other games, upscalers or
  chain layouts may still misread — treat the number as a strong hint
  rather than a measurement.
- **Field pairing** — for interlaced sources the analyzer compares frame
  N against N-2 (same field parity) instead of N-1, so alternating field
  pairs are no longer counted as new frames (previously a false 50/60 Hz
  pole-rate reading on 25 fps interlaced content).
- **Interpolation detection (BETA)** — detects motion-adaptive
  interpolation as produced by the RetroTink 4K upscaler. An
  interpolated frame sits almost exactly at the mean of its two
  neighbours (low fit error), while a genuine frame "pops" above that
  mean; the detector finds those peaks and counts only genuine frames.
  **This only works with a RetroTink 4K with motion adaptive enabled** —
  the interpolator emits 60 unique frames, so without this detector any
  classic frame-diff counter reads a flat 60 regardless of the real
  game rate.
- Preset pickers (combo boxes) for sensitivity, pixel threshold and
  sample step with verified values; aliased presets (identical values)
  keep the last selected label instead of flipping to the primary one.
- Standalone `Show frametime (ms) line` toggle (replaces the embedded
  frametime in the old window line).

### Changed

- **Analysis moved to a dedicated worker thread.** The frame analysis
  used to run on the OBS video thread; slow analysis (e.g. full
  sampling on 4K) throttled the whole render pipeline to ~30 fps and
  falsified every reading (the OBS status bar dropped from 60/60). Now
  `filter_video` only copies the luma plane into a queue and all
  analysis, counting and publishing happen on the worker, which
  naturally drops frames when it cannot keep up.
- **PS2 preset values changed from full sampling (0.0001 / pixel 1 /
  step 1, ~33-78 ms per frame, CPU-bound) to the Modern values
  (0.0005 / pixel 4 / step 8, ~0.5 ms per frame)** — identical readings
  on every tested title, without choking the CPU or the preview.
- The FPS readout holds the last real measured rate on static scenes
  (unchanged behaviour, now verified on PS2 content as well).

### Tested on (PS2 → capture card → RetroTink 4K, OBS preview stable 60/60)

| Game | Actual rate | Readout |
|---|---|---|
| Tekken 5 | 60 fps | 60 |
| Genji (PAL) | 60 fps | 60 |
| Devil May Cry (PAL) | 50 fps | 50 |
| 24: The Game | 30 fps | 30 |
| Shadow of the Colossus | 20 fps | 20 |

## [0.9.7] — 2026-12-09

### Added

- `Signal preset` in Detection: one click applies tuned detection values
  for a signal family — **Modern / progressive (PS5-class)** (sensitivity
  0.0005, pixel threshold 5, step 32) or **Retro / interlaced
  (PS3-class)** (sensitivity 0.0002, pixel threshold 40, step 3),
  plus **Retro / dark scenes (PS3-class)** (pixel threshold 12) for dark
  titles that compress luma near zero.
  Values are console-verified against an on-console FPS counter (Akari
  on PS3: 11-30 fps games read correctly). Manually editing a slider
  switches the preset back to Custom.
- Separate graph font (`Graph caption font`) independent of the FPS
  stats text font; empty stays derived from the stats font (3/4 size).
- `Overlay refresh rate` setting (10/30/60 fps, default 30).
- `proc=` column in the per-second log: average analysis cost in ms.
- Debug frame-timing histogram (one-shot ~5 s of arrival gaps) and debug
  bypass-render toggle under **Frame timing (debug)**.

### Changed

- **FPS readout holds the last real measured rate on static scenes**
  instead of counting arrivals: a frame-doubled 30 fps console read 60
  on a paused frame while the console's own counter said 30. Now motion
  reads the true rate and a paused frame holds it.
- Overlay main FPS shows the 1 s window rate, not the EMA (EMA
  converged too slowly on wildly varying console framerates and kept
  showing inflated values). The log line also reports `ema=` for
  comparison.
- Graph surface sizes are clamped to sane bounds (1280x180 max).
- Tear analysis now runs only when tear detection is enabled (~4-5 Mops
  per 4K frame saved in the default config).

### Fixed

- **Preview/recording stutter caused by the overlay**: the QPainter overlay
  was repainted on the OBS render thread; oversized graph surfaces (up to
  3500 px wide) stalled the whole video pipeline. Overlay painting now
  runs on a dedicated background thread and the render thread only
  uploads the finished bitmaps (`OBS_ALLOW_DIRECT_RENDERING` is used for
  the source pass, removing a full-resolution intermediate texture per
  frame).
- FPS=0 forever when the source is static from the first frame (the
  static-mode arm required a previously counted frame).
- Filter properties dialog crash (properties apply callback re-entering
  the property view).

## [0.9.6] — 2026-12-09

### Added

- **Motion-compensated screen-tear detection (BETA, opt-in)** in
  `FrameAnalyzer`. The previous narrow-band frame-diff heuristic was
  blind to tears during camera motion (the whole frame changes,
  `band=1.0`). The new detector aligns consecutive captured frames by
  their dominant vertical shift and looks for the tear signature: two
  change regions separated by a near-zero band, confirmed by a moving
  within-frame discontinuity. **Note:** capture-card feeds are frame
  buffered, so screen tears are mostly invisible to it; on vsync-locked
  sources there are none at all, and scene artifacts (static UI lines,
  parallax, moving objects) can be mistaken for tears. Off by default.
- **Tear markers on the graphs**: FPS and frametime graphs draw a red
  vertical line at every sample flagged as a tear.
- New settings: `Tear min change (fraction of rows)` and
  `Tear shared-band gap (fraction)`.

### Changed

- Tear frames are now counted as NEW frames (RTSS-style), so fps and
  frametime stay correct during tearing instead of undercounting.
- Tear detection is **disabled by default** (experimental/BETA).
- Overlay FPS readouts now show **two decimals** (e.g. `FPS 59.94`, `win 59.94 | 16.67 ms`).

## [0.9.5] — 2026-12-08

### Changed

- Renamed the project to **NRG Framerate Analyzer**. The OBS filter id is now
  `nrg_framerate_analyzer`, the binary is `nrg-framerate-analyzer.dll` and the
  locale key is `NRGFramerateAnalyzer.Name`. Existing filter instances must be
  re-added once; the tuned defaults reproduce the previous layout.

## [0.9.4] — 2026-12-08

### Changed

- Factory defaults now match the tuned profile used for capture-card work:
  Impact 20 font, sensitivity `0.0005`, 1 s update interval, 1800×150
  framerate graph, 900×150 frametime graph 180 px above the bottom edge,
  100 ms frametime axis, text background 0%, framerate graph background 20%,
  offset X 10, and the changed/counters lines hidden. New filter instances
  start with this layout; existing instances keep their saved settings.

## [0.9.3] — 2026-12-08

### Added

- Per-graph history length. The framerate graph gets its own selector with
  30 / 60 / 90 / 120 / 240 frames; the frametime graph keeps the 30–600 frame
  slider.

### Changed

- The former "Graph history (shared)" section is gone. Its slider moved into
  the frametime graph section, where it now applies, since the framerate graph
  has an independent length.

## [0.9.2] — 2026-12-08

### Added

- Vertical second gridlines on the framerate graph, selectable as off /
  every 30 frames / every 60 frames. Lines are anchored to the newest sample,
  so each line marks one second of history at that frame rate.

## [0.9.1] — 2026-12-08

### Changed

- Filter properties reorganized into collapsible sections: Detection,
  Text overlay, Framerate (FPS) graph, Frametime graph, Graph history,
  Tearing. Property keys are unchanged, so existing settings persist.

## [0.9.0] — 2026-12-07

### Added

- Independent width and height per graph (`fps_graph_w/h`, `ft_graph_w/h`).
- Per-surface background opacity sliders for the text panel, the framerate
  graph and the frametime graph (0–100%).

### Changed

- Background color is now RGB-only; transparency is controlled exclusively by
  the three opacity sliders.

## [0.8.2] — 2026-12-07

### Added

- Show/hide toggles for each graph and for the window/changed/counters lines,
  each with a descriptive label.

### Fixed

- Axis labels are clamped inside the graph bounds, so the maximum value (for
  example `100.00`) is no longer clipped at the top edge.

## [0.8.1] — 2026-12-07

### Added

- Graph width range extended to 100–3840 px and height to 40–2160 px.

### Changed

- Frametime graph uses three divisions with two-decimal millisecond labels
  (for example 33.33 / 66.67 / 100.00).
- Axis value labels moved into a left margin sized to the widest label, so the
  topmost label is never cut off.

## [0.8.0] — 2026-12-07

### Added

- The framerate and frametime graphs are independently placeable, each with
  its own position and pixel offsets.
- Fixed axis maximum per graph: 30/60/120/240 fps and 8–240 ms.
- Labelled gridlines and a live current-value readout in the graph corner.
- Separate GPU textures per surface (text, framerate graph, frametime graph).

## [0.7.1] — 2026-12-07

### Added

- Graph captions, Y-axis value labels and a live current-value readout.

## [0.7.0] — 2026-12-07

### Added

- Framerate and frametime line graphs with configurable history length, size
  and colors.
- Screen-tear detection based on a narrow band of changed rows.

## [0.6.0] — 2026-12-07

### Added

- Live changed-pixel ratio (`chg %`) and windowed FPS next to the stable EMA,
  for field diagnosis without reading the OBS log.

## [0.5.4] — 2026-12-07

### Changed

- Detection defaults tuned for analog capture chains: `pixel_threshold = 1`,
  `sensitivity = 0.05`, `sample_step = 3`. The capture card re-digitizes the
  60 Hz carrier and adds A/D noise, so an "any change" rule reported 30 fps
  content as 60. Settings migration `detect_v3`.

## [0.5.3] — 2026-12-07

### Fixed

- Removed the trailing `obs_source_process_filter_end()` call, which re-blitted
  the unmodified input texture over the overlay.

## [0.5.2] — 2026-12-07

### Fixed

- Overlay rendering reverted to the proven unconditional
  `begin_pass` / `set_texture` / `draw_sprite` path; guarding on the
  `begin_pass` result silently suppressed the entire overlay.

## [0.5.1] — 2026-12-07

### Fixed

- Settings migration via the `detect_v2` key, which is intentionally absent
  from the defaults so the migration can actually trigger.

### Changed

- Detection threshold slider capped at 5%; higher values classified almost
  everything as a duplicate.

## [0.5.0] — 2026-12-07

### Changed

- Rendering through the OBS base effect, removing the `effect_setval_inline`
  parameter spam.
- Any-change detection with a versioned settings migration.

## [0.4.0] — 2026-12-07

### Added

- Qt text overlay: font picker, text and background colors, nine anchor
  positions and pixel offsets. Painted with QPainter into an RGBA image,
  uploaded to a texture and composited in `video_render`.

## [0.3.0] — 2026-12-07

### Added

- Detection settings (sensitivity, pixel threshold, sampling step, update
  interval) with persistence.

## [0.2.0] — 2026-12-07

### Added

- `frame-analyzer.hpp`: pure C++ frame-difference core with luma extraction for
  NV12, I420, I422, I444, YUY2, UYVY, YVYU, BGRA, BGRX, RGBA and Y800, a
  sampling grid, NEW/REPEATED classification, FPS, frame time and duplicate
  counters.

## [0.1.0] — 2026-12-07

### Added

- Initial plugin skeleton: native 64-bit OBS filter, id `fps_overlay`,
  display name "NRG Framerate Analyzer". Loads in OBS Studio 33.0.3.

[0.9.3]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.9.2...v0.9.3
[0.9.2]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.9.1...v0.9.2
[0.9.1]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.9.0...v0.9.1
[0.9.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.8.2...v0.9.0
[0.8.2]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.8.1...v0.8.2
[0.8.1]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.8.0...v0.8.1
[0.8.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.7.1...v0.8.0
[0.7.1]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.7.0...v0.7.1
[0.7.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.6.0...v0.7.0
[0.6.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.5.4...v0.6.0
[0.5.4]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.5.3...v0.5.4
[0.5.3]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.5.2...v0.5.3
[0.5.2]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.5.1...v0.5.2
[0.5.1]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.5.0...v0.5.1
[0.5.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/nrgeek00/nrg-framerate-analyzer/compare/v0.1.0...v0.2.0
