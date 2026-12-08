# Contributing

Thanks for taking the time to improve NRG Framerate Analyzer. This document covers the
practical details: how to build, how the code is organized, and what a good
pull request looks like.

## Getting started

1. Fork the repository and clone your fork.
2. Build with the presets described in [docs/BUILDING.md](docs/BUILDING.md).
3. Install the resulting binary into OBS and verify the filter still loads and
   renders before making changes.

## Code layout

| File | Responsibility |
|------|----------------|
| `src/nrg-framerate-analyzer.cpp` | OBS filter lifecycle, settings, rendering, overlay layout |
| `src/frame-analyzer.hpp` | Pure C++ frame-difference core (no libobs dependency) |
| `data/locale/en-US.ini` | Localized filter name |
| `cmake/`, `.github/`, `build-aux/` | Build scaffolding from obs-plugintemplate |

The analyzer is deliberately free of OBS types so it can be exercised with
synthetic frames. If you change detection behaviour, prefer adding a small
self-contained test or a reproducible description in the pull request over
tuning constants by feel.

## Code style

- C++17, 4-space indentation, 80-column soft limit.
- Run `clang-format` before committing — the repository ships `.clang-format`
  and CI enforces it.
- CMake files are formatted with `gersemi` (`.gersemirc`).
- Comments in English, in complete sentences, explaining *why* rather than
  restating the code.
- No new external dependencies without prior discussion in an issue.

## Commit messages

Conventional, imperative, scoped where useful:

```
feat(graph): add vertical second gridlines
fix(render): avoid double blit in video_render
docs(settings): document history length semantics
```

Keep the subject under 72 characters. Put rationale and measurement details in
the body.

## Pull request checklist

- [ ] Builds cleanly with `cmake --preset windows-x64` (and any other platform
      you touched).
- [ ] `clang-format` applied; CI format check passes.
- [ ] Filter loads in OBS 33.0.3 and the overlay renders.
- [ ] Existing settings still load (no key renames without a migration).
- [ ] `CHANGELOG.md` updated under an appropriate heading.
- [ ] Documentation updated if behaviour or settings changed.

## Reporting bugs

Open an issue with the bug report template. Include:

- OBS version and OS build.
- Source type (capture card model, NDI, window capture, …), resolution and
  frame rate.
- The filter's Detection settings.
- Relevant lines from the OBS log (`Help → Log Files → View Current Log`).
  The plugin logs under the `[nrg-framerate]` prefix.

## Scope

The plugin measures delivered frames and draws an overlay. Feature requests
that require hooking into games, graphics APIs or vendor SDKs are out of scope
by design.
