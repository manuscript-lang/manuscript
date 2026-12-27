# Match Or-Patterns and Integer Literal Range Patterns

* Status: **Implemented** (2026-12-26)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: Stage 2 of the concise & fast Manuscript proposal

## Summary

- Problem: Grouping multiple `match` cases or byte/integer ranges required repeating arm bodies or rewriting `match` as verbose `if`/`else if` chains, hurting readability and preventing jump-table dispatch.
- Change: Add `|` or-patterns across `match` arms (enums, literals, interfaces) and `..` / `..=` integer literal range patterns on all integer scrutinee types, with unified overlap/exhaustiveness checking and `MT_SWITCH` lowering for multi-case enum matches.
- Decision requested: Ship as Stage 2 alongside the stdlib helpers in Stage 1.

## Motivation

Lexers, parsers, IR walks, and protocol decoders spend a large share of their code classifying bytes, tokens, AST/MIR opcodes, and integer ranges. Without `|` and `..` / `..=` in `match`:

- Classifying ASCII bytes required chained `if`/`else if` comparisons instead of a single declarative `match` expression.
- Enums with many variants that share one handler had to duplicate the arm body across every variant or route through extra one-line helpers.
- Multi-case enum matches lowered exclusively to linear `MT_CONDBR` chains even when all arms dispatched on dense integer tags.

## Proposed solution

```manuscript
fn classify_byte(b UInt8) String {
	return match b {
		b'0'..=b'9' => "digit"
		b'a'..=b'z' | b'A'..=b'Z' | b'_' => "ident"
		b' ' | b'\t' | b'\r' | b'\n' => "space"
		_ => "other"
	}
}

fn first_operand(expr &Expr) Int {
	return match expr {
		Add(x, _) | Sub(x, _) | Neg(x) => x
		Zero => 0
	}
}
```

## Detailed design

### Syntax

- Add `MS_T_DotDotEq` (`..=`) in the lexer (`src/compiler/syntax/lex.c`) ahead of `..`.
- Outside `match` arm patterns, `..=` is rejected at parse time with a clear message pointing users to half-open `start..end` for loops and range values.
- Inside `match` arms (`src/compiler/syntax/parse_expr.c`):
  - A pattern atom parses a literal, optional `-` + integer literal, wildcard `_`, or case/type path (with optional positional payload bindings).
  - Integer/literal patterns may be followed by `..` or `..=` and a second literal bound (`start..end` half-open, `start..=end` inclusive).
  - Multiple pattern atoms in one arm are separated by `|` (newlines allowed after `|`).
  - Match guards (`if`) and nested constructor patterns remain rejected.

### Type checking and exhaustiveness (`src/compiler/check/match.c`)

- **Integer scrutinees:** Accept all integer builtin types (`Int`, `Int8`, `Int16`, `Int32`, `UInt8`, `UInt16`, `UInt32`, `UInt64`), not only `Int`.
- **Literal ranges (`..` / `..=`):**
  - Only valid on integer scrutinees; non-integer scrutinees report a targeted type error.
  - Both bounds must be integer literals within the scrutinee's range.
  - Empty or reversed ranges (`5..5`, `10..2`, `10..=2`) are rejected.
  - Exact integer literals are recorded as 1-element closed intervals `[v, v]` in the same portable signed/unsigned interval list as range patterns, catching literal-vs-literal duplicates, range-vs-range overlaps, literal-in-range, and range-over-literal uniformly without `__int128`.
- **Or-patterns (`|`):**
  - `_` cannot appear inside a `|` list; wildcards remain a single final `_ =>` arm.
  - Every alternative in an arm contributes to duplicate detection and exhaustiveness (e.g. `true | false => 1` or covering all enum variants across `|` arms is exhaustive without `_`).
  - Payloaded enum alternatives combined with `|` must bind the exact same set of non-`_` local names with identical resolved types. Positional order may differ (`Pair(a, b) | Swap(b, a)`), and unneeded fields may be ignored with `_` (`Add(x, _) | Neg(x)`). All occurrences of a shared binding name resolve to the same `MS_REF_LOCAL` ID.

### HIR, ownership, and MIR lowering

- **HIR (`src/compiler/hir/hir_match.c`):**
  - `HirSwitchArm` gains `alt_index` (`UINT32_MAX` when one branch target serves all alternatives of an arm).
  - When a multi-alternative arm has **no** named bindings, `HT_SWITCH` jumps directly to the single shared arm block (zero duplication).
  - When a multi-alternative arm **has** named bindings, HIR emits one tiny trampoline block per alternative (`npreds == 1` directly from `HT_SWITCH`), extracts that alternative's payloads into the shared binding locals (with `HS_STORAGE_LIVE`), and jumps to the single shared arm body block. This satisfies `hir_verify` and `hir_own` without duplicating arm bodies and guarantees exact move/borrow/drop behavior for owned heap payloads (`String`, `List`, etc.).
- **MIR lowering (`src/compiler/lower/hir_lower_ops.c`):**
  - Range patterns emit signed (`MCC_GE` + `MCC_LE`/`MCC_LT`) or unsigned (`MCC_UGE` + `MCC_ULE`/`MCC_ULT`) short-circuit comparisons.
  - Multi-case enum matches (`>= 3` concrete case entries, including or-patterns) lower to `MT_SWITCH` on the enum tag, enabling LLVM and Cranelift jump-table / binary-search dispatch with zero backend duplication.

### Diagnostics and tooling

- Formatter (`src/tooling/format.c`): formats `..=` tightly like `..` and preserves ` | ` spacing and multi-line `|` arms idempotently.
- Linter (`src/tooling/lint_matches.c`, `src/tooling/lint_imports.c`) and symbol occurrences (`src/tooling/occurrence.c`): iterate all `ms_arm_pat_count(arm)` alternatives.

## Fit with the language

- **Memory model:** Unchanged. Borrowing a scrutinee borrows every alternative's payload; moving an owned scrutinee moves only the matched alternative's payload into the shared local and drops unmoved fields cleanly.
- **Agent ergonomics:** Eliminates repetitive boilerplate and surfaces direct mechanical fixes for every invalid shape (overlapping range, empty range, wildcard in `|`, mismatched binding names/types, `..=` outside `match`).
- **Names and syntax:** Reuses `|` (already used in union types) and `..` (already used for half-open ranges), adding `..=` strictly inside `match` patterns where inclusive bounds (`b'0'..=b'9'`, `250..=255`) avoid off-by-one and integer-overflow traps.
- **Platforms:** Portable C17 signed/unsigned range checking and shared MIR `MT_SWITCH` lowering; identical behavior across Linux, macOS, and Windows.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| Lexer & parser (`src/compiler/syntax/`) | Lex `..=`, parse `|` and `..`/`..=` patterns, reject `..=` outside `match` | `tests/diagnostics/syntax/inclusive-range-outside-match.ms` |
| Type checker (`src/compiler/check/match.c`) | Extract match checking; check `|`, integer ranges, overlap, shared bindings | `tests/diagnostics/types/match-or-and-range-errors.ms` |
| HIR & ownership (`src/compiler/hir/hir_match.c`) | Per-alternative binding trampolines for multi-pat owned/borrowed payloads | `tests/lang/control-flow/match-or-and-range-patterns.ms` |
| MIR lowering (`src/compiler/lower/hir_lower_ops.c`) | Range comparisons and `MT_SWITCH` jump table for multi-case enum matches | `tests/lang/control-flow/match-or-and-range-patterns.ms` |
| Tooling (`src/tooling/`) | Format `..=`, update match/import lints and occurrences for multi-pat arms | `tests/lang/control-flow/match-or-and-range-patterns.ms` |
| Docs (`documentation/core-language/control-flow/pattern-matching.md`) | Document `|` and `..` / `..=` with runnable examples | `tools/repo-check.ms` + book examples |

## Compatibility

- Fully backwards-compatible for valid Manuscript programs.
- Updates `tests/diagnostics/syntax/match-arm-guard-and-combined-pattern.ms` (which previously asserted `1 | 2` was rejected; the guard rejection assertion remains).

## Alternatives considered

- **Only half-open `..` without `..=`:** Requires writing `b'0'..b':'` or `250..256` (which overflows `UInt8`), causing bugs at integer upper bounds.
- **Allowing `..=` everywhere (loops and range expressions):** Unnecessary surface area outside `match` and conflicts with Manuscript's single half-open range convention for slices and `for` loops.
- **Duplicating arm bodies per `|` alternative in HIR:** Bloats code size and breaks single-evaluation / maintainability; per-alternative trampolines only emit payload extraction into shared locals and jump to one body.
