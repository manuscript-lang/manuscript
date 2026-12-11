# src/driver

The build driver: turns a checked program into a native executable. Used by `cli` commands (`build`, `run`, `test`, `bench`, `emit`); knows nothing about argument parsing.

- `pipeline.c`: one build request end to end (toolchain, build type, units, link). `backend.c`: lower, optimize, emit and compile one module.
- `units.c`: how a program splits into compilation units. `objects.c`: the object cache. `cache_keys.c`, `key_hash.h`, `link_manifest.c`: what each cache entry is keyed by.
- `cache_root.c`: where the cache lives for a path. `install_layout.c`: where the installed toolchain and runtime are.
