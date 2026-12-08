# Security policy

## Supported versions

Only the latest released version receives fixes.

| Version | Supported |
|---------|-----------|
| 0.9.x   | ✅ |
| < 0.9   | ❌ |

## Scope

NRG Framerate Analyzer is a local OBS Studio plugin. It does not open network sockets,
spawn processes, load remote content or collect telemetry. Its attack surface is
therefore limited to:

- parsing of video frames supplied by OBS;
- the settings blob stored in the scene collection;
- the rendered overlay images.

Issues that are in scope include crashes, out-of-bounds reads or writes, integer
overflows in frame geometry handling, and unbounded memory growth triggered by
crafted input.

## Reporting a vulnerability

Please **do not open a public issue**. Use GitHub's private vulnerability
reporting on the repository's *Security* tab, or contact the maintainer
directly.

Include:

- affected version and platform;
- a description of the issue and its impact;
- reproduction steps, ideally with the source format and resolution;
- any crash log or OBS log excerpt.

You can expect an acknowledgement within a few days. Once a fix is available,
the report will be credited in the release notes unless you prefer otherwise.
