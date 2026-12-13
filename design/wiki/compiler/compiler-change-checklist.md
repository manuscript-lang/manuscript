[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler change checklist

Verified: rules gathered from compiler, syntax, and build work; linked lessons carry the evidence.

Apply when: changing anything under `src/compiler/`.

Use for `src/compiler/` (`syntax`, `project`, `check`, `modcache`, `own`, `lower`, `mir`, `mirdata`, `mirpass`, `opt`, `llvm`, `emit`, `emit_cl`, `link`). Read [architecture](../../../documentation/contributing/architecture.md), [`src/README.md`](../../../src/README.md), [`src/compiler/README.md`](../../../src/compiler/README.md), relevant [compiler rules](../../../documentation/contributing/compiler/_index.md), and [language](../language/index.md) / [compiler lessons](index.md); syntax work also reads the [grammar](../../../documentation/core-language/basics/grammar.md).

- Pipeline: `syntax` -> `project` -> `check` (typed HIR) -> `own` -> `lower` -> `mir`, `mirpass`, `opt` -> `emit` (LLVM IR text) or `emit_cl` (Cranelift Debug) -> `link` (object, `lld`, runtime archive). Keep diagnostics attributable to source.
- Diagnostic remedies must preserve the source expression rather than substituting its ownership root, and check proposed repairs as valid source (`ms check`).
- Recovery is editor analysis only; diagnostics prevent executable generation. Entry validation checks `fn main()` returns `Void`, `Void!`, `Int?!`, or `Int` (`lower_func.c`).
- Layering is enforced by `ms_lint` from `src/layers.txt`: includes cross only downward. Lowering reads checker and ownership facts and never adds a second ownership analysis; new exit shapes go in `tools/close-matrix.ms` first.
- Scope-end cleanup belongs to the elaborate pass (`src/compiler/mirpass/mir_elab.c`): lowering emits `scope.begin/own/disown/mark/end` and never closes or drops bindings at scope end. Release shorthands (`alt.unbox`, `alt.release`, `type.release`) expand in `mir_expand_owned` (`src/compiler/mirpass/mir_expand.c`), not in the emitter.
- Resolve nominal symbols, implementations, defaults, and effects in `check`; reuse checked identities in consumers. Interface implementations must match operation parameter names (`src/compiler/check/implements.c`).
- Return completeness composes reachable exits; keep checking unreachable branches for source errors.
- Keep manifest/alias/path/overlay identity in `src/compiler/project` (test symlinked roots, confined overlays, dangling links, malformed manifests).
- Lower in source evaluation order, including defaults and cleanup on every exit (`src/abi/README.md` records layouts and ABI).
- `var` field arguments (`f(var self.out)`) change in place when they do not overlap another `var` argument; long scalar list literals lower as static `memcpy` data rather than huge functions.
- Keep passes linear (or n log n) in source size ([lesson](compile-speed.md)).
- Drop/clone glue (`src/compiler/mirpass/mir_glue.c`, `src/compiler/mirdata/`) generates MIR helpers only for types the program drops or clones; MIR passes/emitters read extern roles (`MR_*` in `mir.h`) and flags (`pure`, `fresh`, `reads`, `retains`) from declarations (`src/compiler/check/externs.c`), never function names.
- Run `ctest --preset ci`, `cmake --build --preset ci --target lint`, `make repo-check`, and `make conform`; run `make perf-counts` after changing generated glue or inlined helpers.

## Syntax and parsing

- `src/compiler/syntax/ast.h` owns the untyped tree and positions; checked semantics belong in `compiler/check`. Use `src/compiler/syntax/walk.h` for traversal.
- Update parser, checker, lowering, formatting, and inspection together when a syntax node changes; preserve exact offsets/line/column across LF/CRLF and partial recovery (`src/tooling/partial.c`).
- Every block is braced and `=>` holds one expression; route new syntax shapes through [tooling](../tooling-and-docs/tooling-change-checklist.md).
- Every source function-value thunk has an owned-result callable ABI, and lowering copies earlier `var` arguments for omitted defaults only when the default names them (`lower_call.c`).
- Distinguishing user code from standard-library checkout copies (such as `repo-check` checking `src/stdlib/*.ms`): use `ms_check_is_user_module(program, module)` rather than `module < program->user_modules`. User `extern fn` calls resolve to `MS_REF_NATIVE` (not `MS_REF_FUNCTION`), and `ms_message_format` uses `%z` (not `%zu` or `%llu`) for `size_t`.
- A user `extern type` is a C pointer C owns: the C compiler lowers it to `MIR_PTR` (`lower_types.c`). Never give it runtime drop glue (`msrt_obj_drop` faulted "object without drop"). Fixture: `tests/lang/misc/extern-type-c-handle.ms`.
- `Ptr[T]` (`@std/c.ms`) is the C pointer: `MS_BUILTIN_Ptr` lowered to `MIR_PTR` with its operations in `lower/lower_c.c`. Read, write and `at` need a `T` C holds. Fixtures: `tests/lang/misc/c-pointer.ms`, `tests/diagnostics/types/c-pointer-read-needs-c-value.ms`.
- Verified (2026-12-12): one name-resolution check serves every module: the scope walk (`ms_check_names`). It used to skip bundled stdlib, so an unknown callee there passed `ms check` and crashed lowering ("a name does not refer to a parameter..."). Bundled modules loaded lazily are walked body by body in `ms_check_deferred_body` (`ms_check_names_body`); the type checker's own unknown-name report is only for case names. Fixture: `tests/lang/projects/std-checkout-unknown-name` (a checkout copy under `src/stdlib/` beside `src/layers.txt` counts as bundled).
- Name resolution (2026-12-09, #8701): the scope walk lets any loaded enum's case name through so a case can come from the expected type; the type checker must report the name when no visible case resolves (`body_report_unknown_binding`). Otherwise diagnostics depend on which stdlib modules happen to load.

- Verified: emit code must name a multi-leaf operand with `emit_name`, never a raw `%vN`/`%vN.k`: a value with more leaves than `wide_leaves` (a list or bytes) lives in a cell and has no `%vN`. Debug conform passed while 131 Release fixtures failed with "use of undefined value" (list ops, #8770), so `tools/conform/suite.ms` replays the run phase as Release too.
- Verified: a closure's body must end like a named function's. `lower_lambda_body` finished closures with `unit_result` true, so a `Void!` closure that fell off the end after `?` returned void and failed MIR verification (#8849); finish it with `fn_finish_body(&fn, false)` so the implicit `ok()` is added (`tests/lang/closures/closure-falls-off-end-after-try.ms`).
- Verified (2026-12-12): a plain borrowed parameter stored in a local record (`b := Builder(hir: hir)`) is a copy of the parameter in a slot, not an ICE; the borrow rule already forces `hold` when the record outlives the call (`tests/lang/ownership/borrowed-parameter-kept-in-a-local-record.ms`). A field read of a number or Bool (`start := self.ast.span(t).start`) is a copy, not a borrow of `self` (`number-read-from-borrowed-field-is-a-copy.ms`). ms1 is written for `UInt64` lengths and indexes; keep it type-checking and building after stdlib API changes (`ms build tools/ms1/cli/ms.toml`).
