# One write-back node in the self-hosted HIR

* Status: **Proposed** (2026-12-07, commit a4854b37; reviewed by an independent skeptical reviewer, findings folded in)
* Authors: Claude
* Implementation: this PR
* Issue: #7764

## Summary

- Problem: `compiler/flow` and `compiler/own` recognize "an entry binding goes back into its place" by guessing from the shape of a store, in five places.
- Change: one `HK_WRITEBACK` node, made by the checker for the `if var` end, and the shape guesses deleted.
- Decision requested: approve the node and the stricter result (ms1 rejects what C rejects).

## Motivation

`if var v = place[key]? { .. }` copies the entry into `v` and, when the body ends, stores `v` back (`entry_writeback`, `tools/ms1/hir/src/check_expr.ms`). That store was an ordinary `HK_PTR_STORE`, so the passes had to guess:

- `flow.ms`, `HK_PTR_STORE`: a store whose value is a local in `entry_views` ends a borrow instead of moving.
- `flow.ms`, `HK_MAP_SET`, `HK_LIST_SET`: the same test on the value of `m[k] = v`.
- `own/check.ms`, `HK_LIST_SET`, `HK_MAP_SET`: `writes_back` is true for any `var` local, which skips the "cannot change" check.

The last two make ms1 accept programs C rejects (measured on `08a9faa9`; C `ms` and ms1 on the same file):

```ms
fn main() Void {
	var m = {"a": 1}
	if var v = m["a"]? {
		v += 5
		m["a"] = v
	}
	print(m)
}
```

C: `cannot change `m` while `v` borrows it`. ms1: prints `Map(a: 6)`. No source in the repository relies on it, since C `ms` builds all of it.

## Detailed design

- `hir.ms`: `HK_WRITEBACK` (143); `a` is the element address (`HK_MAP_ELEM_ADDR` or `HK_LIST_ELEM_ADDR`), `b` is a `HK_LOCAL_GET` of the entry binding, type `TY_VOID`. `entry_writeback` is the only producer.
- `compiler/flow`: reads both operands (`USE_READ`), never moves the binding. The `entry_views` shape tests in the `HK_PTR_STORE`, `HK_MAP_SET` and `HK_LIST_SET` branches are deleted, so a hand-written `m[k] = v` of an entry view is an ordinary store and the borrow check rejects it, as C does. `entry_views` stays: it still marks which locals view an entry (for `HK_LOCAL_SET` write-through).
- `compiler/own`: `HK_WRITEBACK` is handled like `HK_PTR_STORE` (changes the base place). The `writes_back` shape tests in the `HK_LIST_SET` and `HK_MAP_SET` branches are deleted; those stores always count as a change to the container, and the stored `var` local is moved as in C (any `var` local used to skip both).
- `compiler/mir`: lowers to `MOP_PTR_STORE`, so LLVM and Cranelift are unchanged.
- Exits: `break`, `continue` and `return` still emit the node through `writebacks` in `check_state.ms`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/hir` | new tag, producer | `hir_test_flow.ms`: `if var` body has an `HK_WRITEBACK` |
| `compiler/flow`, `compiler/own` | read the tag; shape tests removed | `tests/diagnostics/types/if-var-entry-written-back-by-hand-rejected.ms` (C and ms1 agree) |
| `compiler/mir` | lower the tag | `tests/lang/maps/if-var-entry-put-back-on-every-exit.ms` (Release and Debug) |

Measured: `check` replay 2877/2877 with ms1; `run` results for the affected fixtures equal ms1 from main.

## Alternatives considered

- Do nothing: the shape guesses stay and keep ms1 accepting code C rejects.
- A flag on `HK_PTR_STORE`: the same distinction hidden in a field that every pass must remember to read.
- Keep the `MAP_SET` and `LIST_SET` exceptions and add the node only for `if var`: the guesses remain for a form nothing produces.
