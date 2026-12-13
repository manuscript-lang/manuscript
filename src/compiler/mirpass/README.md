# src/compiler/mirpass

The passes between lowering and the emitter, each rewriting a `MirModule` in place (`mir_pipeline.h`). Includes `compiler/mir` and `compiler/mirdata`; nothing here is read by the optimizer or the emitters.

- `mir_elab.c`, `mir_elab_emit.c`: drop elaboration (move-state dataflow over scope markers; placement of drops, closes and drop flags).
- `mir_expand.c`: depth guards, stack-bound splitting, list checks/growth as explicit blocks, and ownership shorthands as reads, drops and frees.
- `mir_glue.c`: planning and emission of drop, clone, slot, block, closure and JSON-tree glue functions.
- `mir_lower_ops.c`: array results written into caller storage, clone/drop ops into plain calls and copies, and the pipeline driver (`prepare`, `finish`).
- `pass_internal.h`: what these passes share.
