[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler change checklist

Verified: rules gathered from compiler, syntax, and build work; linked lessons carry the evidence.

Apply when: changing anything under `src/compiler/`.

Use for `src/compiler/` (`syntax`, `project`, `natives`, `check`, `own`, `lower`, `mir`, `opt`, `llvm`, `emit`, `emit_cl`, `link`). Read [architecture](../../../documentation/contributing/architecture.md), [`src/README.md`](../../../src/README.md), [`src/compiler/README.md`](../../../src/compiler/README.md), relevant [compiler rules](../../../documentation/contributing/compiler/_index.md), and [language](../language/index.md) / [compiler lessons](index.md); syntax work also reads the [grammar](../../../documentation/core-language/basics/grammar.md) and [editor recovery lessons](../tooling-and-docs/editor-recovery-must-preserve-delimiter-continuations.md).

- Pipeline: `syntax` -> `project` -> `check` (typed HIR) -> `own` -> `lower` -> `mir` and `opt` -> `emit` (LLVM IR text) or `emit_cl` (Cranelift Debug) -> `link` (object, `lld`, runtime archive). Keep diagnostics attributable to source.
- Diagnostic remedies must preserve the source expression rather than substituting its ownership root, and check proposed repairs as valid source (`ms check`).
- Recovery is editor analysis only; diagnostics prevent executable generation. Entry validation checks `fn main()` returns `Void`, `Void!`, `Int?!`, or `Int` (`lower_func.c`).
- Layering is enforced by `ms_lint` from `src/layers.txt`: includes cross only downward. Lowering reads checker and ownership facts and never adds a second ownership analysis; new exit shapes go in `tools/close-matrix.ms` first.
- Scope-end cleanup belongs to the elaborate pass (`src/compiler/mir/mir_elab*.c`): lowering emits `scope.begin/own/disown/mark/end` and never closes or drops bindings at scope end. Release shorthands (`alt.unbox`, `alt.release`, `type.release`, `opt.unbox`) expand in `mir_expand_owned`, not in the emitter.
- Resolve nominal symbols, implementations, defaults, and effects in `check`; reuse checked identities in consumers. Interface implementations must match operation parameter names (`src/compiler/check/implements.c`).
- Return completeness composes reachable exits; keep checking unreachable branches for source errors.
- Keep manifest/alias/path/overlay identity in `src/compiler/project` (test symlinked roots, confined overlays, dangling links, malformed manifests).
- Lower in source evaluation order, including defaults and cleanup on every exit (`src/abi/README.md` records layouts and ABI).
- `var` field arguments (`f(var self.out)`) change in place when they do not overlap another `var` argument; long scalar list literals lower as static `memcpy` data rather than huge functions.
- Keep passes linear (or n log n) in source size ([lesson](compiler-passes-use-the-right-algorithm-and-data-structure-f.md)).
- Drop/clone glue (`mir_glue*.c`, `mir_desc.c`) generates MIR helpers only for types the program drops or clones; MIR passes/emitters read extern roles (`MR_*` in `mir.h`) and flags (`pure`, `fresh`, `reads`, `retains`) from `src/compiler/natives`, never function names.
- Run `ctest --preset ci`, `cmake --build --preset ci --target lint`, `make repo-check`, and `make conform`; run `make perf-counts` after changing generated glue or inlined helpers.

## Syntax and parsing

- `src/compiler/syntax/ast.h` owns the untyped tree and positions; checked semantics belong in `compiler/check`. Use `src/compiler/syntax/walk.h` for traversal.
- Update parser, checker, lowering, formatting, and inspection together when a syntax node changes; preserve exact offsets/line/column across LF/CRLF and partial recovery (`src/tooling/partial.c`).
- Every block is braced and `=>` holds one expression; route new syntax shapes through [tooling](../tooling-and-docs/tooling-change-checklist.md).
- Every source function-value thunk has an owned-result callable ABI, and lowering copies earlier `var` arguments for omitted defaults only when the default names them (`lower_call.c`).
- Distinguishing user code from standard-library checkout copies (such as `repo-check` checking `src/stdlib/*.ms`): use `ms_check_is_user_module(program, module)` rather than `module < program->user_modules`. User `extern fn` calls resolve to `MS_REF_NATIVE` (not `MS_REF_FUNCTION`), and `ms_message_format` uses `%z` (not `%zu` or `%llu`) for `size_t`.
- A user `extern type` is a C pointer C owns: the C compiler lowers it to `MIR_PTR` (`lower_types.c`), ms1 marks its word `is_foreign` (no drop, plain-bytes descriptor, not a runtime word). Never give it runtime drop glue (`msrt_obj_drop` faulted "object without drop"). Narrow C arguments are widened per `c_ext` (`tools/ms1/mir/src/c_call.ms`). Fixture: `tests/lang/misc/extern-type-c-handle.ms`.
- `Ptr[T]` (`@std/c.ms`) is the C pointer: `MS_BUILTIN_Ptr` lowered to `MIR_PTR` with its operations in `lower/lower_c.c`; in ms1 an `is_foreign` + `is_data` word (copies, never dropped) whose bodiless operations bind to `ms_c_ptr_*` and lower to MIR (`tools/ms1/hir/src/c_ops.ms`, `LowerFn.lower_c_op`, `MOP_C_LOAD`/`MOP_C_STORE`). Read, write and `at` need a `T` C holds; both compilers report the same error. A generic extern type's methods must be instantiated per instance in ms1 (`instantiate_struct`). Fixtures: `tests/lang/misc/c-pointer.ms`, `tests/diagnostics/types/c-pointer-read-needs-c-value.ms`.
- Name resolution (2026-12-09, #8701): the scope walk lets any loaded enum's case name through so a case can come from the expected type; the type checker must report the name when no visible case resolves (`body_report_unknown_binding`). Otherwise diagnostics depend on which stdlib modules happen to load.
