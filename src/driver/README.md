# src/driver

The build driver: turns a checked program into a native executable. Used by `cli` commands (`build`, `run`, `test`, `bench`, `emit`, `clean`); knows nothing about argument parsing.

- `pipeline.c`, `pipeline.h`: install layout, cache root, `.mslink` manifests, output stamps, and end-to-end link pipeline.
- `backend.c`: object cache loop (`ms_objects_make`), canonicalized CGU cache keys, lowering, MIR passes, CGU partitioning, and Cranelift/LLVM emission.
- `driver_internal.h`: shared internal driver helpers.
