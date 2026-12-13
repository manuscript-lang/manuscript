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

## Syntax, lowering, and emit invariants

- `src/compiler/syntax/ast.h` owns the untyped tree (`walk.h` for traversal); checked semantics belong in `compiler/check`. Update parser, checker, lowering, formatter, and LSP together when a syntax node changes; preserve exact offsets/line/column across LF/CRLF and partial recovery (`src/tooling/partial.c`).
- Every source function-value thunk has an owned-result callable ABI; lowering copies earlier `var` arguments for omitted defaults only when the default names them (`lower_call.c`).
- User `extern type` and `Ptr[T]` (`@std/c.ms`, `lower/lower_c.c`) lower to `MIR_PTR` (`lower_types.c`) with no runtime drop glue.
- One name-resolution check (`ms_check_names`) serves every module, including lazily loaded stdlib bodies (`ms_check_deferred_body`). See [checking.md](checking.md) for checker/name-resolution details.
- Emit code must name multi-leaf operands via `emit_name`, never raw `%vN`/`%vN.k` (wide values live in cells); test both Debug and Release (`tools/conform/suite.ms` replays `run` in Release).
- Finish closure bodies with `fn_finish_body(&fn, false)` so `Void!` closures falling off the end get implicit `ok()` (`lower_closure.c`).
- Plain borrowed parameters stored in a local record copy into a slot (`hold` is required only when escaping); scalar reads from borrowed fields (`self.ast.span(t).start`) are copies, not borrows. After stdlib API changes, verify `ms build tools/ms1/cli/ms.toml` still builds.
