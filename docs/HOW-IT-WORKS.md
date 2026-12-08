# How it works

This document explains the measurement pipeline, the reasoning behind the
algorithm, and the rendering path.

---

## 1. Why measure content instead of asking the engine

A game's own FPS counter reports what the engine *rendered*. On a capture chain
there is another question: **how many distinct frames actually arrived?**

A capture card can deliver a 60 Hz signal that contains only 30 distinct frames
per second — the card repeats each frame twice. A naive "frames per second"
counter watching the signal would report 60. NRG Framerate Analyzer instead compares frame
*content*: repeated frames are recognized as duplicates and excluded from the
measurement. The same logic covers interlaced/pulldown cadences, still images on
a live feed, and any source where delivery rate and content rate differ.

## 2. Frame intake

OBS calls the filter's `filter_video` callback for every decoded frame. Each
frame carries a pixel format, dimensions and a timestamp in nanoseconds.

Supported formats for luma extraction:

`NV12`, `I420`, `I422`, `I444`, `YUY2`, `UYVY`, `YVYU`, `BGRA`, `BGRX`,
`RGBA`, `Y800`.

Only the luma (brightness) plane is read. Chroma carries no useful information
for frame-difference detection, and skipping it keeps the cost low.

## 3. Sampling grid

Reading every pixel of a 1920×1080 frame at 60 Hz would be wasteful. Instead the
analyzer walks a regular grid with a configurable stride (`sample_step`,
default 3 px in both axes), which inspects roughly one ninth of the pixels.

The sampled values are kept in a `prev_` buffer between frames, so each new
frame is compared against the previous one position by position.

## 4. Classification: new versus duplicate

For every grid position:

```
delta = |luma_current − luma_previous|
changed = delta >= pixel_threshold
```

Then:

```
changed_ratio = changed_samples / total_samples
is_new        = changed_ratio > sensitivity
```

Two thresholds, two jobs:

- **`pixel_threshold`** filters out per-pixel noise. An analog capture chain
  re-digitizes the signal and adds A/D noise of a few luma levels; with a
  threshold of 1, genuine content still passes while sub-threshold noise does
  not accumulate into false positives.
- **`sensitivity`** decides how much of the frame must change for the frame to
  count as new. A sparse change (a HUD element, a small animation) still
  exceeds a 5% ratio on a real content update, while noise stays far below it.

### Why a changed-pixel ratio rather than a mean difference

A mean-difference metric averages over the whole frame. Large static areas
dominate it, so a small but real update can vanish into the average, while
uniform sensor noise can push the mean up. A **ratio of changed samples** is
scale-free: it answers "how much of the picture moved?", which is exactly the
question that separates a new frame from a repeated one.

## 5. Metrics

- **Frame time** — interval between two consecutive *new* frames, in
  milliseconds. Duplicates do not update it.
- **Instant FPS** — `1000 / frame_time`.
- **EMA FPS** — `ema = ema × 0.7 + instant × 0.3`. This is the large `FPS`
  number in the overlay; it damps single-frame jitter without hiding a real
  drop for long.
- **Windowed FPS** — new frames divided by elapsed time over the
  `update_interval` window. Shown as `win …` on the second line; it reacts
  faster than the EMA but is noisier.
- **Changed ratio** — the `chg %` line, useful when tuning detection.
- **Counters** — cumulative new frames, duplicates and tears since the filter
  was created.

## 6. Tear detection

For each new frame the analyzer records which sample rows changed, then
computes the span between the first and last changed row as a fraction of the
sampled grid height.

Screen tearing and partial updates share a signature: the change is confined to
a narrow horizontal band while the rest of the frame is identical to the
previous one. When that span is below `tear_threshold` (default 0.35), the frame
is counted as a tear.

This is a heuristic, not a proof. It is tuned to be quiet on normal content and
to fire on the classic "one strip updated, everything else static" pattern.

## 7. History and graphs

Every processed frame appends one sample to each history buffer:

- the current EMA FPS, for the framerate graph;
- the last frame time, for the frametime graph.

Each graph has its own length: the framerate graph uses a fixed set of
30/60/90/120/240 frames, the frametime graph a 30–600 frame slider. Buffers are
trimmed from the front, so the newest sample is always at the right edge.

Because one sample equals one frame, a vertical gridline every 60 samples marks
exactly one second at 60 fps. Gridlines are anchored to the newest sample and
walk backwards, so they stay aligned with "now" as the graph scrolls.

## 8. Rendering

The overlay is not a Qt widget. Each surface is painted off-screen:

1. `QPainter` draws into a `QImage` in `Format_RGBA8888` — text, panel
   background, gridlines, axis labels, polyline.
2. The image is uploaded to a `gs_texture` (recreated only when the surface
   size changes).
3. `video_render` composites the textures as sprites over the filtered frame,
   using the OBS base effect's `Draw` technique.

Repaints are throttled to roughly 30 Hz, independent of the source frame rate.
Graph geometry is computed in pixels, so changing width or height rescales the
plot without touching the data.

### A note on the render path

The filter deliberately does **not** call `obs_source_process_filter_end()` at
the end of `video_render`. That call performs a second blit of the unmodified
input texture, which paints over anything drawn before it. The frame is already
complete: `obs_source_process_filter_tech_end()` blits the input, and the
overlay sprites are drawn on top afterwards.

## 9. Limitations

- The measurement reflects **delivered** frames. If a source drops frames
  before OBS sees them, the filter cannot know.
- A completely static scene produces no new frames; the overlay shows
  `measuring...` until content moves.
- Very dark or very uniform content gives the analyzer little to compare; the
  reliability check exists to keep such frames from producing bogus readings.
- Tear detection is a heuristic based on the changed-row span, not a
  pixel-exact tear-line detector.
