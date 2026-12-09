# src/compiler/opt

The MIR optimiser. `mir_optimize` (`opt.h`) runs the passes in `opt_pipeline.c`, the same for every build type except that `opt_leafinline` copies small leaf
bodies only when the back end inlines nothing (`MirModule.inline_leaves`, Cranelift): the early
module steps, up to three rounds of the per-function passes on a copy of each function, and the late steps. Shared
declarations live in `opt_internal.h` and shared helpers in `opt_pipeline.c`. Allowed includes: see `src/layers.txt`.

With `verify`, the module is verified once, after the last step, and the failure is written to `error`.
