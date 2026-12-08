# Settings reference

Every option exposed by the filter, grouped exactly as it appears in the OBS
properties dialog. Values are stored per filter instance.

Ranges and defaults below are taken from the source; the **key** column is the
persisted settings key and is useful when editing a scene collection by hand.

---

## Detection

Controls how a frame is classified as new or duplicate.

| Option | Key | Type | Range | Default | Description |
|--------|-----|------|-------|---------|-------------|
| Detection threshold (fraction of changed samples) | `sensitivity` | float slider | 0.0000 – 0.05, step 0.0001 | `0.0005` | Minimum fraction of sampled pixels that must change for a frame to count as new. Lower values make detection more sensitive; the upper bound is capped at 5% because higher values classify almost everything as a duplicate. |
| Pixel threshold (luma) | `pixel_threshold` | int slider | 1 – 64 | `1` | Minimum absolute luma difference for a single sample to count as changed. Raise it on noisy analog capture chains. |
| Sampling step (px) | `sample_step` | int slider | 1 – 32 | `3` | Distance between sampled pixels in both axes. `3` inspects roughly one ninth of the pixels; `1` inspects every pixel. |
| Update interval (s) | `update_interval` | int | 1 – 10 | `1` | Window used for the windowed FPS reading and the periodic log line. |
| Reliability check | `reliability_check` | bool | on/off | `on` | Rejects measurements taken from frames whose content is too uniform to be trusted. |

> **Tuning tip.** If a 30 fps game reads 60, the capture chain is adding noise:
> raise **Pixel threshold** to 2–4 first, then lower **Sensitivity**.

## Text overlay

The text panel with FPS, window FPS, changed ratio and counters.

| Option | Key | Type | Range | Default | Description |
|--------|-----|------|-------|---------|-------------|
| Font | `font` | OBS font picker | — | Impact, 20 | Face, size, bold and italic. |
| Text color | `text_color` | color | — | `#FFFFFFFF` | Text color, including alpha. |
| Background color | `bg_color` | color (RGB) | — | `#000000` | Panel color. Transparency comes from the opacity slider, not from the color alpha. |
| Background opacity (%) | `text_bg_opacity` | int slider | 0 – 100 | `0` | Panel opacity. `0` makes the background fully transparent. |
| Position | `position` | list | 9 anchors | Top Left | Anchor for the panel: top/middle/bottom × left/center/right. |
| Offset X (px) | `offset_x` | int | 0 – 200 | `10` | Horizontal offset from the anchor. |
| Offset Y (px) | `offset_y` | int | 0 – 200 | `8` | Vertical offset from the anchor. |
| Show 'win FPS \| frametime (ms)' line | `show_win` | bool | on/off | `on` | Second line: windowed FPS and the last frame time. |
| Show 'chg %' (changed-pixel ratio) line | `show_chg` | bool | on/off | `off` | Third line: fraction of sampled pixels that changed on the last new frame. |
| Show 'new \| dup \| tear' counters line | `show_newdup` | bool | on/off | `off` | Fourth line: session counters. |

The first line (`FPS`) is always shown.

## Framerate (FPS) graph

Line graph of the measured frame rate.

| Option | Key | Type | Range | Default | Description |
|--------|-----|------|-------|---------|-------------|
| Show framerate (FPS) graph | `show_fps_graph` | bool | on/off | `on` | Master toggle for this graph. |
| History length (frames) | `fps_history_len` | list | 30 / 60 / 90 / 120 / 240 | `120` | Number of frames stretched across the graph width. At 60 fps, 120 frames is two seconds. |
| Width (px) | `fps_graph_w` | int | 100 – 3840 | `1800` | Graph width. |
| Height (px) | `fps_graph_h` | int | 40 – 2160 | `150` | Graph height. |
| Line color | `fps_graph_color` | color | — | `#FFFFD400` | Graph line color. |
| Background opacity (%) | `fps_bg_opacity` | int slider | 0 – 100 | `20` | Graph background opacity. |
| Position | `fps_pos` | list | 9 anchors | Bottom Left | Anchor for the graph. |
| Offset X (px) | `fps_off_x` | int | 0 – 400 | `8` | Horizontal offset from the anchor. |
| Offset Y (px) | `fps_off_y` | int | 0 – 400 | `8` | Vertical offset from the anchor. |
| Axis max (fps) | `fps_axis_max` | list | 30 / 60 / 120 / 240 | `60` | Top of the value axis. Values above the maximum are clamped. |
| Second gridlines (vertical) | `fps_vgrid_step` | list | Off / 30 / 60 frames | `60` | Vertical lines every 30 or 60 samples. One history sample is one frame, so a line every 60 samples marks one second at 60 fps. Lines are anchored to the newest sample. |

## Frametime graph

Line graph of the interval between consecutive new frames.

| Option | Key | Type | Range | Default | Description |
|--------|-----|------|-------|---------|-------------|
| Show frametime graph | `show_ft_graph` | bool | on/off | `on` | Master toggle for this graph. |
| Width (px) | `ft_graph_w` | int | 100 – 3840 | `900` | Graph width. |
| Height (px) | `ft_graph_h` | int | 40 – 2160 | `150` | Graph height. |
| Line color | `ft_graph_color` | color | — | `#FF00B4FF` | Graph line color. |
| Background opacity (%) | `ft_bg_opacity` | int slider | 0 – 100 | `50` | Graph background opacity. |
| Position | `ft_pos` | list | 9 anchors | Bottom Left | Anchor for the graph. |
| Offset X (px) | `ft_off_x` | int | 0 – 400 | `8` | Horizontal offset from the anchor. |
| Offset Y (px) | `ft_off_y` | int | 0 – 400 | `180` | Vertical offset from the anchor. |
| Axis max (ms) | `ft_axis_max` | float slider | 8.0 – 240.0, step 0.5 | `100.0` | Top of the value axis in milliseconds. The graph is divided into three labelled sections. |
| History length (frames) | `history_len` | int | 30 – 600, step 30 | `120` | Number of frames stretched across the graph width. |

## Tearing

| Option | Key | Type | Range | Default | Description |
|--------|-----|------|-------|---------|-------------|
| Tearing detection | `tear_detect` | bool | on/off | `on` | Counts a new frame as a tear when its changes are confined to a narrow horizontal band. |
| Tear band threshold (fraction of height) | `tear_threshold` | float slider | 0.10 – 0.90, step 0.05 | `0.35` | Maximum height of the changed band, as a fraction of the frame height, for the frame to count as a tear. |

---

## Notes on anchors

Both the text panel and each graph accept nine anchors: Top Left, Top Center,
Top Right, Middle Left, Center, Middle Right, Bottom Left, Bottom Center,
Bottom Right. The anchor is combined with the per-surface pixel offset, so the
final position is always `anchor + offset`, measured inward from the frame
edge.

## Notes on history

One sample is appended per processed frame, not per second. This is why the
framerate history is expressed in frames: at 60 fps, 60 samples equal one
second, and the vertical second gridlines line up with the time axis exactly.
The framerate and frametime graphs keep independent histories, so changing one
does not reset the other.
