# Runtime natives take the general C ABI

## Metadata

- **Status**: Proposed, 2026-12-07, main `7226245a`. Skeptical review: two passes; both asked for fixes (builtin methods, inline ops, twins, counts, handle/addr/ErrSlot rows, `@checks`, stage order), applied here.
- **Authors**: Claude, for Chinmay
- **Implementation**: stage 1 (scalar natives) is PR 8499, merged. Stage 2 progress on 2026-12-08: BigInt (#8563), Decimal (#8565), 19 declared handle and promise rows (#8567) and 5 runtime internals (#8568) dropped; see Progress below.
- **Direction** (Chinmay, 2026-12-07): "we dont need any special casing to call runtime functions, we can pass in structs and c args easily. if we cant represent runtime calls in C ABI we've failed."

## Summary

- 669 natives (after stage 1; 290 `msrt_`, 379 `msstd_`) are called through `ms_native_sigs[]`, a table generated from `ms-sig` comments in `src/runtime/**/*.h`. Eight lowering and ownership files read it (`lower_call.c`, `lower_extern.c`, `lower_native.c`, `lower_native_roles.c`, `lower_object.c`, `lower_text.c`, `callable.c`, `result_borrows.c`).
- Make the C signature a pure function of the `.ms` `extern fn` declaration, using the ordinary C ABI rules for structs and pointers. Delete the table and its consumers.
- Decision (Chinmay, 2026-12-07): "we don't need those, just standardize on signature": no marks, no new syntax; the signature alone fixes the call.

## Motivation

- Every native has three descriptions of one call: the `.ms` `extern fn`, the C prototype, and the `ms-sig` comment. They are kept equal by hand.
- Lowering special-cases by name: `msstd_json_decode` is swapped for `msstd_json_parse_tree` in `fn_status_call`; `fn_shape_extern_call` and `fn_value_extern_call` walk `kinds[]` to place slots.
- A C function and a runtime function are the same thing to the machine. The C ABI path (`extern fn` on C types, structs by value up to 16 bytes, `Ptr[T]`, `CFn`) already exists and costs nothing extra.
- Measured (stage 1): removing `ms-sig` from 34 scalar natives changes no generated code. A 3M-call `is_alphabetic` loop is 1,026,879,721 instructions before and after (callgrind, Release).
- Counted on main after stage 1 (`grep` of `ms-sig:` in `src/runtime`): 669 sigs, 235 status (`-> u8`) results, 412 with `@domain`, 119 with `ErrSlot`, 87 with descriptors, 216 taking object handles, 19 `@leaf`, 11 `@borrows`, 6 `@keeps`, 3 `@inline`, 2 `@checks`, 1 `@twin`.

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
| object handle (`Listener`, `Conn`, ...) | `const ObjCell<T>*`; an out handle is a pointer to that pointer |
| address of one value (`NS_ADDR_IN/MUT`) | the address of a slot the call builds for it |
| result `T` that is a scalar | the C return value |
| result `Bool` of an inline op (`list_pop`) | a `u8` presence flag, payload through the out pointer |
| result `T` that is not a scalar | a trailing out pointer |
| result `T!` | C return is a `u8` status (`src/abi/status.h`); payload goes through the out pointer; a last error-string pointer is added when the status can carry text |

- Descriptor parameters keep today's positions (`d` follows the value it describes, not the end); the derived prototype must match them.
- The runtime layouts are the ones `src/abi/layout.h` and `shape.h` already fix. They get `extern type` mirrors in `@std/c.ms` so both the checker and a Manuscript-side caller see them.
- Whole-value shape tables (`NS_SHAPE`) become the same descriptor rule: a generic parameter that is read through its shape adds one shape pointer.
- The domain a failure names (`@domain=filesystem`, 412 entries) is the only error text lowering supplies today. It moves into the Manuscript wrapper, which passes it to `msstd_status_error` (`src/stdlib/core/core.ms`).
- No marks, and no new syntax: the declaration already says what the marks said, with modes and types the language has (`hold`, `var`, `move`, `&T`; `msrt_string_fields` is already `hold text String` returning `List[&String]`). Audit of all 34 marked natives: `@borrows` (7: `string_view`, `bytes_view`, `string_fields`, `string_lines`, `string_split_first`, `string_view_bytes`, `bytesbuilder_view`) become a `&T` result; `@keeps` (3: `list_remove`, `list_remove_take`, `list_truncate`) and `NS_*_MUT` become a `var` first parameter; `@leaf` (19) is the default for an extern with no `!` result, since such a native neither parks nor faults; `@checks` (1, `list_insert`) becomes a plain call in the Manuscript wrapper before the move; `@inline` (4) and `@twin` (1) are lowering of named builtin operations, chosen by the method binding. Pointer parameters are borrows for the call, and a native never keeps an argument.
- The prototype in the C header stays the source of truth for C. A generated check compares it with the prototype derived from the declaration and fails the build on a mismatch, replacing today's hand-kept pairing.
- Builtin methods (`msrt_list_pop`, `msrt_list_set`, `msrt_list_insert` and the other 171 `msrt_list/map/set/string/bytes` natives; 98 `msrt_` externs are declared today against 290 sigs) have no `extern fn`: `ms_native_sig_find_method` binds them by type and operation. Each gets an `extern fn` declaration in `src/stdlib`, and the method binding names that declaration. This is the largest part of the work and is why stage 4 is split by module.
- Inline operations (`@inline=list_pop`, `list_append`, `list_set` in `lower_native_list.c`) are not C calls, as `ms-op` natives are not. They stay as lowering of a named operation, selected by the builtin-method binding of the declaration, never by a symbol-name compare. The generic call path must not replace them: it would cost speed.
- Natives with no one-to-one pairing are split so each is one plain call: `msstd_json_decode[T]` becomes two externs and the Manuscript wrapper chooses; `@twin` siblings become two declared externs and the optimiser pairs them by the declared name list in one place, not by suffix. The pre-call `@checks` becomes a plain call in the Manuscript wrapper before the move.
- `ms-op` natives (108, lowered to MIR instructions such as `fceil`) are untouched: they never call C.
- The table does not survive as a cache: stage 5 deletes `native_sigs.h`, `EmbedNativeSigs.cmake` and every `ms_native_sig_find` call.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/lower/lower_extern.c`, `lower_native.c`, `lower_call.c`, `lower_object.c`, `lower_text.c` | one rule-driven call builder, no `kinds[]` walks | conformance run, `ctest` |
| `src/compiler/natives/native_sig.c`, `lower_native_roles.c`, `own/callable.c`, `own/result_borrows.c` | derive borrow and keep behavior from the convention | borrow fixtures in `tests/lang` |
| `src/compiler/check/externs.c` | check the derived prototype | `tests/diagnostics/types` |
| `src/stdlib/c.ms`, `src/stdlib/internal/*.ms` | layout mirrors; builtin-method declarations | `ms test` |
| `src/runtime/**/*.h` | delete `ms-sig` comments | prototype check |
| `cmake/EmbedNativeSigs.cmake`, `native_sigs.h` | deleted | build |

## Alternatives considered

- **Do nothing, plus a generated check that each C prototype matches its `ms-sig`.** Cheap and worth doing as stage 2 anyway, but keeps the table and the name special cases. Rejected by the owner direction.
- **Convert only scalars** (stage 1). Done; it is the cheap part and proves no cost, but leaves 670 entries.
- **Hand-write a C wrapper per native in Manuscript** (as for libm). Adds a call layer per native and the value natives cannot be wrapped without the same layout mirrors.
- **Generate `ms-sig` from the `.ms` declarations.** Keeps the table and its consumers; moves the duplication instead of removing it. It also cannot cover builtin methods, which have no declaration today.

## Stages

1. Scalar natives with no flags (34): done, PR 8499, merged.
2. Re-declare the 34 marked natives with the modes above and make lowering read modes instead of flags, measuring each of `bench/perf/` before and after; a native that cannot be written this way is fixed, not the compiler. Gates all stages below.
3. Add layout mirrors and the derived-prototype check for the `msstd_` natives and the 98 declared `msrt_` ones, table still in place; the check must agree with every such `ms-sig`. This proves the rules before lowering changes.
4. Declare the undeclared `msrt_` builtin methods as `extern fn` (about 190), extend the check to them.
5. Switch status natives and error strings (domain into the wrapper), then the value natives, one module group per PR, measuring each.
6. Delete the table, `ms_native_sig_find`, the generator and the comments.

Each stage keeps instruction counts equal or lower on `bench/perf/` plus a list-heavy and a string-heavy workload (the scalar loop in stage 1 proves nothing for collections); a stage that costs speed does not land.

## Open questions

- Does reading `&T`, `var` and the no-`!` leaf default lose speed against the flags? Recommendation: measure in stage 2; they carry the same facts, so none is expected.
- `@inline` (3) may be leftover. Recommendation: audit in stage 3 and drop what no longer changes code.

## Progress (2026-12-08, main `b9344cb9`)

Chinmay confirmed the direction: everything is expressed as the ordinary C ABI, with no new keyword.

- Rows left: 193 after #8568; `@borrows` is read from a top-level `&T` result in the PR that lands this section. Only 25 have an `extern fn` in `src/stdlib`; the other 169 are builtin methods (`String`, `Bytes`, `List`, `Map`, `Set`, pipes) that lowering names as `msrt_<type>_<operation>` and the checker types through `src/stdlib/core/intrinsics.ms`.
- A row can be deleted when its call is a plain C call: no flag and no descriptor, or a declaration that already carries the flag's fact. Tried and kept: BigInt operators needed `quotient`, `modulo` and `equal` externs, because operator lowering finds `msstd_<type>_<word>` by name. A Decimal literal and `parse_decimal` must share one declaration (`msstd_decimal_parse(text String, var value Decimal) UInt8`): two shapes under one name made Cranelift on arm64 assert. Tried and reverted: `msstd_http_serving_new` (closure plus error slot; fails `leak_check`) and `msrt_uint_to_string_radix` (found by name from `Int.to_string(radix)`).
- Derivations that need a compiler change, in the order they unblock rows:
  1. `@borrows` (12): read the `&T` result of the interface method in `intrinsics.ms` (`hold fn trim() &String`) through `ms_own_result_borrow_mask`, in `own.c` (4 sites), `lower_extern.c` and `lower_native.c`.
  2. `@keeps` (12) and `NS_*_MUT`: read a `var` receiver from the same declaration.
  3. `@leaf` (20): a native whose declared result has no `!` cannot fault or park, so it is leaf by its signature. A native that does fault today (list index out of range, string concat over the limit) gets a `!` result, or its check becomes a plain call before the move, as `@checks` does. No comment directive and no keyword: Chinmay ruled both out, and `hold`, `&` and `var` stay in the `.ms` declarations, never in the C layer.
  4. Descriptors (92 rows): the call builder appends the element, key and value descriptor of the receiver type after the value it describes, as the C prototype lists them; it needs no table because the builtin method's receiver type names them.
  5. `@checks` (6), `@inline` (6), `@op` (2), `@twin` (1): named lowering of builtin operations, selected by the method binding.
- The table, `ms_native_sig_find`, `native_sig.c`, `native_sigs.h` and `EmbedNativeSigs.cmake` are deleted in the last PR. Done when `grep -rn "ms_native_sig\|ms-sig\|native_sigs" src cmake` finds nothing.
