# src/compiler/lower

Lowers checked AST modules (`MsCheckProgram`) to target-independent `MirModule` functions (`lower.h`, `lower_internal.h`; 15 translation units covering types/glue, vtables/conversions/constants, scopes/closing/destructuring, functions, statements/expressions/calls, places/fields/var-slots, lists/arrays/simd/maps/matches/results, text, closures/function-values/defaults, natives/intrinsics/externs/C ABI, and tests/benches). Allowed includes: see `src/layers.txt`.
