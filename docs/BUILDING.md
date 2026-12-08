# Building from source

The project uses the [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate)
CMake scaffolding: `cmake/common/bootstrap.cmake` pulls in the shared build
logic, and `CMakePresets.json` defines the platform presets.

## Prerequisites

| Platform | Toolchain |
|----------|-----------|
| Windows | Visual Studio 2022 (Desktop C++ workload), CMake 3.28+, Windows 10 SDK |
| macOS | Xcode 16, CMake 3.28+ |
| Linux | GCC/Clang, `build-essential`, `ninja-build`, `pkg-config`, CMake 3.28+ |

On the first configure, CMake downloads the OBS sources and pre-built
dependencies (including Qt 6) into `.deps/`. This requires network access and a
few hundred megabytes of disk space. Subsequent builds reuse the cache.

> **Qt is required.** The overlay is painted with `QPainter` into a `QImage`,
> so the plugin needs Qt 6 Core/Gui. The `template` preset in
> `CMakePresets.json` sets `ENABLE_QT: true`; without it the build fails on
> missing Qt headers. `ENABLE_FRONTEND_API` stays `false` — the plugin does not
> use the OBS frontend API.

## Windows

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
```

The binary is written to:

```
build_x64\Release\nrg-framerate-analyzer.dll
```

If `cmake` is not on `PATH`, call it by full path — for a standard Visual Studio
2022 Community installation:

```
C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
```

The preset targets `Visual Studio 17 2022` with the `x64,version=10.0.22621`
toolset.

## macOS

```bash
cmake --preset macos
cmake --build --preset macos
```

Produces a universal (arm64 + x86_64) bundle in `build_macos/`. Code signing and
notarization are driven by the `CODESIGN_IDENT` and `CODESIGN_TEAM` environment
variables; see the upstream template wiki for the full signing setup.

## Linux

```bash
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
```

Produces `build_x86_64/libnrg-framerate-analyzer.so`.

## Installing a local build

Close OBS first — the DLL is locked while OBS runs.

| Platform | Destination |
|----------|-------------|
| Windows | `C:\Program Files\obs-studio\obs-plugins\64bit\nrg-framerate-analyzer.dll` |
| macOS | `~/Library/Application Support/obs-studio/plugins/nrg-framerate-analyzer.plugin` |
| Linux | `~/.config/obs-studio/plugins/nrg-framerate-analyzer/bin/64bit/nrg-framerate-analyzer.so` |

On Windows, writing into `Program Files` requires an elevated shell.

## Continuous integration

The `.github/workflows` directory contains the template's CI:

| Workflow | Trigger | Purpose |
|----------|---------|---------|
| `push.yaml` | push to `main`/`master`, tags | Build and (for tags) draft a release |
| `pr-pull.yaml` | pull request | Build and check formatting |
| `dispatch.yaml` | manual | Build on demand |
| `build-project.yaml` | called by the others | Per-platform build matrix |
| `check-format.yaml` | called by the others | `clang-format` and `gersemi` checks |

CI builds use the `*-ci-*` presets, which enable `CMAKE_COMPILE_WARNING_AS_ERROR`
and `ccache`.

## Releases

Push a semantic-version tag (for example `0.9.5`) to `main`/`master`. The
release workflow builds installers/packages for each platform and attaches them
to a draft release, which can then be published manually.

## Troubleshooting

| Symptom | Cause | Fix |
|---------|-------|-----|
| `Qt6 not found` during configure | `ENABLE_QT` disabled | Use the presets from this repository, or pass `-DENABLE_QT=ON` |
| `libobs` not found | Dependencies not downloaded | Delete `build_*` and `.deps`, reconfigure with network access |
| `cmake` is not recognized | CMake not on `PATH` | Use the full path shown above, or add it to `PATH` |
| Link errors about missing Qt symbols | Mixed Qt versions | Reconfigure from a clean build directory so the downloaded Qt 6 is used |
| Plugin does not appear in OBS | Wrong folder or 32-bit OBS | Verify `obs-plugins\64bit` and that OBS is 64-bit |
