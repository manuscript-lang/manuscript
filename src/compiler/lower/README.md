# src/compiler/lower

Lowers checked AST modules (`MsCheckProgram`) to target-independent `MirModule` functions (`lower.h`, `lower_internal.h`; 24 translation units covering types/glue, scopes/closing/destructuring, functions, statements/expressions/calls, places/fields/var-slots, lists/maps/matches/results, text, closures/function-values/defaults, natives/externs/C ABI, and tests/benches). Allowed includes: see `src/layers.txt`.
