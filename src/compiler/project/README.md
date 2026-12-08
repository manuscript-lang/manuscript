# src/compiler/project

Layer L3a: file names to the module graph the checker reads (`project.h`, `manifest.h`): paths, ms.toml, imports,
packages, the bundled standard-library sources. Allowed includes: see `src/layers.txt`.

Consolidated modules:
- `project.c`: errors, shared path helpers, bundled stdlib table (`cmake/EmbedStdlib.cmake`), CLI file targets, and module discovery.
- `resolve.c`: local/alias import resolution and `[embed]` generated modules.
- `load.c`: module graph loading, cycle detection, overlays, and deferred parse completion.
- `toml.c`: TOML subset scanner and surgical manifest edits (`ms add`, `ms remove`).
- `manifest.c`: `ms.toml` validation for `[project]`, `[aliases]`, `[embed]`, `[dependencies]`, `[effects]`, `[link]`, and `[workspace]`.
- `lock.c`: `ms.lock`, package cache index hashing, package specs, and semver requirements.
- `attach.c`: workspaces, package effect checks, and attaching locked/workspace packages.
- `solve.c`: Cargo-style dependency resolution.

