# src/compiler/mirpass

The passes between lowering and the emitter, each rewriting a `MirModule` in place (`mir_pipeline.h`). Includes `compiler/mir` and `compiler/mirdata`; nothing here is read by the optimizer or the emitters.

- `mir_elab.c`, `mir_elab_emit.c`: drop elaboration (move-state dataflow over scope markers; placement of drops, closes and drop flags).
- `mir_depth.c`: the depth guard and stack-bound splitting. `mir_expand.c`: list checks and growth as explicit blocks; ownership shorthands as reads, drops and frees.
- `mir_glue.c`: planning and emission of drop, clone, slot, block, closure and JSON-tree glue functions. `mir_array_ret.c`: array results written into caller storage.
- `mir_lower_ops.c`: the last pass, clone/drop ops into plain calls and copies, and the pipeline driver (`prepare`, `finish`).
- `pass_internal.h`: what these passes share.
