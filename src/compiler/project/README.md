# src/compiler/project

Layer L3a: file names to the module graph the checker reads (`project.h`, `manifest.h`): paths, ms.toml, imports,
packages, the bundled standard-library sources. Allowed includes: see `src/layers.txt`.

Consolidated modules:
- `project.c`: errors, shared path helpers, bundled stdlib table (`cmake/EmbedStdlib.cmake`), CLI file targets, module discovery, import resolution, and `[embed]` generated modules.
- `load.c`: workspaces, package effect/index checks and wiring, module graph loading, cycle detection, overlays, and deferred parse completion.
- `manifest.c`: TOML subset scanner and `ms.toml` validation for `[project]`, `[aliases]`, `[embed]`, `[dependencies]`, `[effects]`, `[link]`, and `[workspace]`.
- `lock.c`: package specs, semver requirements, reading `ms.lock`, and package cache paths.

The package commands own what only they run: the dependency solver, the `ms.lock` writer and the package index (`src/cli/package_solve.c`), and the `ms add` / `ms remove` edits (`src/cli/manifest_edit.c`). The loader reports every problem of a module that does not parse only when its caller passes a recovering parser (`MsLoadOptions.partial`, `src/tooling/partial.c`).
