[Wiki](../index.md) › [Compiler and build](index.md)

# Compiler change checklist

Verified: rules gathered from compiler, syntax, and build work; linked lessons carry the evidence.

Apply when: changing anything under `src/compiler/`.

Use for `src/compiler/` (`syntax`, `project`, `natives`, `check`, `own`, `lower`, `mir`, `opt`, `emit`, `emit_cl`, `link`). Read [architecture](../../../documentation/contributing/architecture.md), [`src/README.md`](../../../src/README.md), [`src/compiler/README.md`](../../../src/compiler/README.md), relevant [compiler rules](../../../documentation/contributing/compiler/_index.md), and [language](../language/index.md) / [compiler lessons](index.md); syntax work also reads the [grammar](../../../documentation/core-language/basics/grammar.md) and [editor recovery lessons](../tooling-and-docs/editor-recovery-must-preserve-delimiter-continuations.md).

- Pipeline: `syntax` -> `project` -> `check` (typed HIR) -> `own` -> `lower` -> `mir` and `opt` -> `emit` (LLVM IR text) or `emit_cl` (Cranelift Debug) -> `link` (object, `lld`, runtime archive). Keep diagnostics attributable to source.
- Diagnostic remedies must preserve the source expression rather than substituting its ownership root, and check proposed repairs as valid source (`ms check`).
- Recovery is editor analysis only; diagnostics prevent executable generation. Entry validation checks `fn main()` returns `Void`, `Void!`, `Int?!`, or `Int` (`lower_entry.c`).
- Layering is enforced by `ms_lint` from `src/layers.txt`: includes cross only downward. Lowering reads checker and ownership facts and never adds a second ownership analysis; new exit shapes go in `tools/close-matrix.ms` first.
- Scope-end cleanup belongs to the elaborate pass (`src/compiler/mir/mir_elab*.c`): lowering emits `scope.begin/own/disown/mark/end` and never closes or drops bindings at scope end. Release shorthands (`alt.own`, `alt.unbox`, `alt.release`, `type.release`, `opt.unbox`) expand in `mir_expand_owned`, not in the emitter.
- Resolve nominal symbols, implementations, defaults, and effects in `check`; reuse checked identities in consumers. Interface implementations must match operation parameter names (`src/compiler/check/implements.c`).
- Return completeness composes reachable exits; keep checking unreachable branches for source errors.
- Keep manifest/alias/path/overlay identity in `src/compiler/project` (test symlinked roots, confined overlays, dangling links, malformed manifests).
- Lower in source evaluation order, including defaults and cleanup on every exit (`src/abi/README.md` records layouts and ABI).
- `var` field arguments (`f(var self.out)`) change in place when they do not overlap another `var` argument; long scalar list literals lower as static `memcpy` data rather than huge functions.
- Keep passes linear (or n log n) in source size ([lesson](compiler-passes-use-the-right-algorithm-and-data-structure-f.md)).
- Drop/clone glue (`mir_glue*.c`, `mir_desc_glue.c`) generates MIR helpers only for types the program drops or clones; MIR passes/emitters read extern roles (`MR_*` in `mir.h`) and flags (`pure`, `fresh`, `reads`, `retains`) from `src/compiler/natives`, never function names.
- Run `ctest --preset ci`, `cmake --build --preset ci --target lint`, `make repo-check`, and `make conform`; run `make perf-counts` after changing generated glue or inlined helpers.

## Syntax and parsing

- `src/compiler/syntax/ast.h` owns the untyped tree and positions; checked semantics belong in `compiler/check`. Use `src/compiler/syntax/walk.h` for traversal.
- Update parser, checker, lowering, formatting, and inspection together when a syntax node changes; preserve exact offsets/line/column across LF/CRLF and partial recovery (`partial*.c`).
- Every block is braced and `=>` holds one expression; route new syntax shapes through [tooling](../tooling-and-docs/tooling-change-checklist.md).
- Every source function-value thunk has an owned-result callable ABI, and lowering copies earlier `var` arguments for omitted defaults only when the default names them (`lower_default.c`).
- Distinguishing user code from standard-library checkout copies (such as `repo-check` checking `src/stdlib/*.ms`): use `ms_check_is_user_module(program, module)` rather than `module < program->user_modules`. User `extern fn` calls resolve to `MS_REF_NATIVE` (not `MS_REF_FUNCTION`), and `ms_message_format` uses `%z` (not `%zu` or `%llu`) for `size_t`.
- Static verification assumes a type's `invariant()` on entry to its `fn var` methods, so every way to make or change such a value must be proved: building is limited to constructor functions the verifier checks (MSV010), parts change only through `self` in `fn var T.*` (MSV005, including `var` borrows of fields), and `Data` decoding into the type is refused. Anything the SMT encoder cannot model marks the whole context unverified (MSV009); dropping a branch or call silently once passed false proofs. `ms_strbuild_printf` has no `%x`: an SMT string escape built with it made every non-ASCII literal equal.
