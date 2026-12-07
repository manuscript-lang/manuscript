# Runtime natives take the general C ABI

## Metadata

- **Status**: Proposed, 2026-12-07, main `7226245a`. Skeptical review: first pass found the rule table missed builtin methods, inline ops and twins, and miscounted; this revision addresses them, second pass pending.
- **Authors**: Claude, for Chinmay
- **Implementation**: stage 1 (scalar natives) is PR 8499; the rest is not yet implemented.
- **Direction** (Chinmay, 2026-12-07): "we dont need any special casing to call runtime functions, we can pass in structs and c args easily. if we cant represent runtime calls in C ABI we've failed."

## Summary

- About 730 natives are called through `ms_native_sigs[]`, a table generated from `ms-sig` comments in `src/runtime/**/*.h`. Eight lowering and ownership files read it (`lower_call.c`, `lower_extern.c`, `lower_native.c`, `lower_native_roles.c`, `lower_object.c`, `lower_text.c`, `callable.c`, `result_borrows.c`).
- Make the C signature a pure function of the `.ms` `extern fn` declaration, using the ordinary C ABI rules for structs and pointers. Delete the table and its consumers.
- Decision requested: approve the mapping rules and the parameter marks in Detailed design.

## Motivation

- Every native has three descriptions of one call: the `.ms` `extern fn`, the C prototype, and the `ms-sig` comment. They are kept equal by hand.
- Lowering special-cases by name: `msstd_json_decode` is swapped for `msstd_json_parse_tree` in `fn_status_call`; `fn_shape_extern_call` and `fn_value_extern_call` walk `kinds[]` to place slots.
- A C function and a runtime function are the same thing to the machine. The C ABI path (`extern fn` on C types, structs by value up to 16 bytes, `Ptr[T]`, `CFn`) already exists and costs nothing extra.
- Measured (stage 1): removing `ms-sig` from 34 scalar natives changes no generated code. A 3M-call `is_alphabetic` loop is 1,026,879,721 instructions before and after (callgrind, Release).
- Stage 1 left about 695 `ms-sig` comments: about 240 status results, 462 with `@domain`, 19 `@leaf`, 11 `@borrows`, 6 `@keeps`, 3 `@inline`, 2 `@checks`, 1 `@twin`.

## Detailed design

The C prototype of a native follows from its declared parameter and result types. One rule set, applied by the one general C-call lowering:

| Declared | C parameters |
| --- | --- |
| `Int`, `Float`, `Bool`, sized numbers | by value (`i64`, `f64`, `u8`, ...) |
| `String`, `Bytes`, `List[T]`, `Map`, `Set`, read | one `const` pointer to the value's runtime layout |
| the same, written or consumed | one non-const pointer |
| `Int?` | two parameters: presence flag, payload (today `NS_HAS_RAW`) |
| `T` where `T` is generic | an added trailing descriptor pointer per type parameter (today `ElemDesc`, `KeyDesc`, `ValDesc`, `ValueDesc`) |
| `Fn(...)` | a thunk pointer then the closure environment (today `NS_CMP_FN`) |
| result `T` that is a scalar | the C return value |
| result `T` that is not a scalar | a trailing out pointer |
| result `T!` | C return is a `u8` status (`src/abi/status.h`); payload goes through the out pointer; a last error-string pointer is added when the status can carry text |

- The runtime layouts are the ones `src/abi/layout.h` and `shape.h` already fix. They get `extern type` mirrors in `@std/c.ms` so both the checker and a Manuscript-side caller see them.
- Whole-value shape tables (`NS_SHAPE`) become the same descriptor rule: a generic parameter that is read through its shape adds one shape pointer.
- The domain a failure names (`@domain=filesystem`, 412 entries) is the only error text lowering supplies today. It moves into the Manuscript wrapper, which passes it to `msstd_status_error` (`src/stdlib/core/core.ms`).
- Marks the types do not carry (needs owner decision, see Open questions): which pointer parameters are written (`NS_*_MUT`), which results borrow from an argument (`@borrows`), which natives keep an argument (`@keeps`), and which natives may not block (`@leaf`). Proposal: write them as parameter and function modifiers in the `extern fn` line, reusing `move` for consumed values, instead of comments.
- The prototype in the C header stays the source of truth for C. A generated check compares it with the prototype derived from the declaration and fails the build on a mismatch, replacing today's hand-kept pairing.
- Builtin methods (`msrt_list_pop`, `msrt_list_set`, `msrt_list_insert`, the `@method=` natives, about 140 collection and string natives) have no `extern fn`: `ms_native_sig_find_method` binds them by type and operation. Each gets an `extern fn` declaration in `src/stdlib`, and the method binding names that declaration. This is the largest part of the work and is why stage 4 is split by module.
- Inline operations (`@inline=list_pop`, `list_append`, `list_set` in `lower_native_list.c`) are not C calls, as `ms-op` natives are not. They stay as lowering of a named operation, selected by a mark on the declaration, never by a symbol-name compare. The generic call path must not replace them: it would cost speed.
- Natives with no one-to-one pairing stay explicit in the declaration, not in lowering: `msstd_json_decode[T]` declares the tree constructor and parse symbol it uses; `@twin` and `_take` siblings are named by a mark, not found by suffix (`lower_native_roles.c`).
- `ms-op` natives (109, lowered to MIR instructions such as `fceil`) are untouched: they never call C.
- The table does not survive as a cache: stage 5 deletes `native_sigs.h`, `EmbedNativeSigs.cmake` and every `ms_native_sig_find` call.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/lower/lower_extern.c`, `lower_native.c`, `lower_call.c`, `lower_object.c`, `lower_text.c` | one rule-driven call builder, no `kinds[]` walks | conformance run, `ctest` |
| `src/compiler/natives/native_sig.c`, `lower_native_roles.c`, `own/callable.c`, `own/result_borrows.c` | read borrow marks from the declaration | borrow fixtures in `tests/lang` |
| `src/compiler/check/externs.c` | check the derived prototype, parse the new marks | `tests/diagnostics/types` |
| `src/stdlib/c.ms`, `src/stdlib/internal/*.ms` | layout mirrors; marks on declarations | `ms test` |
| `src/runtime/**/*.h` | delete `ms-sig` comments | prototype check |
| `cmake/EmbedNativeSigs.cmake`, `native_sigs.h` | deleted | build |

## Alternatives considered

- **Do nothing, plus a generated check that each C prototype matches its `ms-sig`.** Cheap and worth doing as stage 2 anyway, but keeps the table and the name special cases. Rejected by the owner direction.
- **Convert only scalars** (stage 1). Done; it is the cheap part and proves no cost, but leaves 670 entries.
- **Hand-write a C wrapper per native in Manuscript** (as for libm). Adds a call layer per native and the value natives cannot be wrapped without the same layout mirrors.
- **Generate `ms-sig` from the `.ms` declarations.** Keeps the table and its consumers; moves the duplication instead of removing it. It also cannot cover builtin methods, which have no declaration today.

## Stages

1. Scalar natives with no flags (34): done, PR 8499.
2. Add layout mirrors and the derived-prototype check, with the table still in place: the check must agree with every current `ms-sig`. This stage proves the rules cover all 704 entries before any lowering changes.
3. Switch status natives (238) and error strings to the rule; measure callgrind on `bench/perf/` per module.
4. Switch string, list, map, shape and descriptor natives, one module group per PR, measuring each.
5. Delete the table, `ms_native_sig_find`, the generator and the comments.

Each stage keeps instruction counts equal or lower on `bench/perf/` plus a list-heavy and a string-heavy workload (the scalar loop in stage 1 proves nothing for collections); a stage that costs speed does not land.

## Open questions

- Spelling of the marks (written, borrows, keeps, leaf). Recommendation: reuse `move` and add one `borrows(arg)` and `leaf` modifier to `extern fn`, nothing else.
- Whether `@inline` (3) and `@checks` (2) are real marks or leftovers. Recommendation: audit in stage 2 and drop what no longer changes code.
