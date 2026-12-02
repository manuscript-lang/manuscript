# A real `Error` record and a result that carries its error type in the self-hosted compiler

* Status: **Proposed** (2026-12-02, commit e4e88f5df8; skeptical review: rejected the four-stage first draft; this is the two-PR revision)
* Authors: [Claude](https://claude.ai/code)
* Implementation: not yet implemented
* Issue: #7713, #7719
* Supersedes / Extracted from: the closed PR #7627, which did this in one change and conflicted with `main`

## Summary

- Problem: the self-hosted checker types a result's error as `String` and keeps only the ok type, so `Error(kind:, details:)` loses fields and `Result[Int, Failure]` shows as `Int!`.
- Change: register the std `Error` record, and give every result type both an ok and an error type, in every layer at once.
- Decision requested: approve two PRs: typed error through hir, mir and both back ends; then cleanup.

## Motivation

The C compiler treats `Error` as the record in `src/stdlib/core/core.ms` (`message`, `kind`, `details`) and `T!` as `Result[T, Error]`. The self-hosted compiler differs:

```ms
fn parse(s String) Int! { return error(Error("bad", kind: "EINVAL")) }
fn main() Void {
	failed := parse("a")
	if failed.is_error() { print(failed.err().message) }
}
```

- `Error(...)` lowers to its first argument (`check_expr.ms:4702-4712`), so `kind` and `details` are dropped at run time. Verified.
- `err()` and `HK_RES_UNWRAP_ERR` are typed `TY_STRING` (`check_methods.ms:4284`), so `err().message` has no field. This hides the hover on `message` in the language server (#7713).
- `make_result_ty(ok) = TY_RESULT_BASE + ok` (`hir/src/types.ms:74`) has no slot for an error type, so `T!E` is unsupported and `ms map` prints `Int!` where C prints `Result[Int, Failure]` (#7719).
- Stdlib tests that read `err.kind` or `err.details` cannot run on the self-hosted compiler. Hypothesis: they account for part of the `--phase test` gap that #7627 measured (228/800 against 194 before it).

## Proposed solution

No language change. The self-hosted compiler adopts what `documentation/core-language/errors` already specifies:

- `Error` is a record with `message String`, `kind String? = null`, `details Map[String, String] = Map[String, String]()`.
- `T!` is `Result[T, Error]` and `T!E` is `Result[T, E]`.
- `err()` answers `E` (borrowed), and `Error(...)` builds the record.

## Detailed design

The first draft had four stages. Review found they cannot land alone: HIR, MIR, `emit` and `emit_cl` share one type-id encoding (`TY_RESULT_BASE = 40000`, `result_ok(ty) = ty - BASE`), and about 56 uses decode it by subtraction (`emit_llvm.ms`, `shape.ms`, `cl_abi.ms`, `cl_rt.ms`, `opt/forward.ms`). A typed `err()` over a string slot in the back ends is a miscompile. So the change is two PRs.

**PR 1: typed error, all layers.**
- `hir`: intern results by pair (`result_oks` / `result_errs`, as `intern_list_ty` does for lists); `result_ok` and a new `result_err` read the table; `make_result_ty(ok)` stays as the `Error` shorthand. `resolve_type_node` accepts `T!E` and `Result[T, E]`. `Error(...)` builds the std record, positional (`Error(text, null, {...})`) or named, with the field defaults; `err()` and `error(x)` use the pair's error type. Remove the `String` to `Error` coercion (`check_types.ms:256`).
- `mir`, `opt`, `emit`, `emit_cl`: replace the arithmetic decoders with the table; the result is `{ i1, T, E }`; `MOP_RES_ERR`, `MOP_RES_UNWRAP_ERR` and `?` carry the error's own type instead of `MIR_TY_STRING` and `%MsString`; `MirModule` carries the tables.
- Status to `Error`: C lowers a failed native's status number with a per-table builder (`src/compiler/lower/lower_extern.c`, `design/wiki/compiler/fallible-native-calls-share-one-error-builder.md`; rows are the `// ms: status` comments in `core.ms`). The self-hosted `mir` has no such builder (`grep status_error compiler` finds nothing), so PR 1 adds one. This is the largest piece. The runtime itself does not change.
- Show rule: `type_show` prints `Int!` when the error type is the std `Error` record (C's `is_error_result` compares the name, `type_ops.c:44`), else `Result[Int, Failure]`.
- Edge cases to cover with tests: `?` between differing error types (`try_check.c`), `wrap_error` and `join_errors` (`core.ms`), a non-record `E`, and moving the `details` map out with `?`.

**PR 2: cleanup.** Delete the `TY_ERROR_VAL` special cases in `emit_cl` (`cl_abi.ms`, `cl_data.ms`, `cl_inst.ms`) and any language-server fallback that exists for the string error.

**Cost gate.** C's `Error` is inline at 11 words, so `Result[T, Error]` is about 97 bytes (`design/wiki/compiler/error-is-an-indirect-record-one-pointer-wide.md`), and that page records a rejected prototype whose frame grew from 0x68 to 0x98. PR 1 reports, before merge, frame size and wall time on the `bench/perf` suite for the self-hosted compiler against `main`; a wall-time regression beyond noise blocks it, and the indirect layout from that page is then the fallback. Dispatch `ci.yml` with `platforms: all` for the larger return layout on macOS and Windows.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/hir` | result table, `Error` record, `T!E` | `hir_test.ms`; `map_calls_test.ms` spelling |
| `compiler/mir`, `compiler/opt` | typed error operand, status builder | `opt_test.ms`, conformance run phase |
| `compiler/emit`, `compiler/emit_cl` | `{ i1, T, E }` layout | `emit_test.ms`, `emit_cl_test.ms`, conformance test phase |
| `compiler/lsp` | none | `label_test.ms` (hover on `err().message`) |

## Motivation evidence still to collect

The implementing PR names the stdlib tests that fail today on `err().kind` or `err().details`, and the `ms map` fixtures that differ (`diagram-effects`, `diagram-errors` run in `map_calls_test.ms`; `diagram-html`, `diagram-json` run in the C conformance suite). Numbers quoted from #7627 (conformance `--phase test` 228/800) come from its description and are unverified here.

## Alternatives considered

- Do nothing: the hover gap stays and `err().kind` never works; rejected because the tests cannot pass without it.
- One change with no cost gate (#7627): it conflicted with `main` in the checker and closed unmerged. This proposal keeps one layered change but adds the gate and the status builder.
- Fix only the `ms map` spelling in `type_show`: needs the error type in HIR anyway.
- Keep `String` and add `kind` as a side table: a second representation of the same record, and `T!E` still impossible.

## Fit with the language

No change to syntax, types or the guide. The one observable change is that programs that read `err().kind` and `err().details` on the self-hosted compiler work as they do on C.
