# src/compiler/opt

The MIR optimiser. `mir_optimize` (`opt.h`) runs the ownership, unwind-site, simplification, and
Cranelift leaf-inlining passes in `opt_pipeline.c`: early module steps, up to three rounds of
per-function simplification and copy elimination (`opt_simplify`, `opt_copyelim`), and late
ownership/string-reuse steps (`opt_strfuse`, `opt_lastuse`, `opt_bytetake`, `opt_copyelim_takes`).
`opt_leafinline` copies small leaf bodies only when the back end inlines nothing (`MirModule.inline_leaves`,
Cranelift). Shared declarations live in `opt_internal.h` and shared helpers in `opt_pipeline.c`.
Allowed includes: see `src/layers.txt`.

With `verify`, the module is verified once, after the last step, and the failure is written to `error`.
