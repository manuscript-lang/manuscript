# Closures borrow the variables they capture

* Status: **Proposed** (2026-12-02, main b1b8dfa0; skeptical review not yet run)
* Authors: Claude (Cranelift parity sweep)
* Implementation: not yet implemented
* Direction: "Non-escaping closures borrow their captures. Escaping closures own them" (`documentation/core-language/types/references.md`)

## Summary

- Problem: the self-hosted compiler copies every capture into the closure's environment, so a closure that changes a captured variable changes only its copy, and a closure called later misses later changes by its maker.
- Change: a non-escaping closure stores a typed borrow of each captured `var` in its environment; an escaping closure keeps owning its captures.
- Decision requested: approve the borrow field (no address-to-int casts) and its HIR/MIR shape.

## Motivation

```
fn main() Void {
	var xs = ["hello"]
	grow := () => { xs.append("more") }
	grow()
	grow()
	size := () => xs[0].length() + xs.length()
	print(f"{size()}")   // expect 8, self-hosted prints 6
}
```

- `check_lambda` (`compiler/hir/src/check_expr.ms`) builds `__env_N` with one by-value field per capture, so the lambda mutates its own copy.
- Fixtures failing today (Debug run): `closures/closure-calls-change-captures-in-turn`, `closure-assigns-capture`, `closures-snapshot`, `question-mark-in-place-edge-cases` closure lines, and the other `lang/closures/*` captured-variable cases.
- The C compiler shares the maker's slot for a variable the lambda changes and the closure does not escape (`src/compiler/lower/lower_closure.c`, `capture_values`); it keeps a cell in the environment when the closure escapes.

## Proposed solution

No syntax change. The ownership rule already in force becomes true in the compiled code:

- non-escaping closure: a captured `var` is borrowed, so the closure and its maker see the same variable;
- escaping closure: the capture moves into the environment and the maker cannot use it again (the ownership checker already reports this, `OwnChecker.check_closure`).

## Detailed design

- HIR: `HirStruct` gains `field_borrows List[Bool]`. A true field has declared type `T` but stores a borrow of a `T`. Only `__env_N` structs set it.
- `check_lambda` marks a capture borrowed when the captured local is `var` (`cap_muts[k]`). The env initializer stores `HK_LOCAL_ADDR(local)` for it instead of `HK_LOCAL_GET`.
- Inside the lifted lambda, a borrowed capture is a `var` parameter, the mechanism that already passes a place by address (`param_is_var`, `HK_LOCAL_ADDR`). The closure call ABI cannot carry extra parameters, so the closure keeps one entry `__lam_N(var env, params...)` that loads each borrowed field and calls `__lam_N_body(var xs, ..., params...)` with those addresses. Body locals stay ordinary locals; reads, writes and mutating calls need no new HIR node.
- MIR: a struct field with `field_borrows[k]` is laid out as one pointer. `MOP_FIELD_GET` on it yields the address (typed `T`, like `MOP_FIELD_ADDR`); `MOP_STRUCT_INIT` stores the address given by `MOP_LOCAL_ADDR`. `verify.ms` checks the operand is an address of the field's `T`. LLVM: `ptr` field; Cranelift: pointer-size slot. No integer cast exists at any layer.
- Escaping: lowering reads the ownership result for the `HK_CLOSURE` node. If it escapes, borrowed fields are rewritten to by-value (the current path), and a `var` the closure changes is moved in, which the checker already enforces. This keeps the one-owner model: a borrow never outlives its maker, an owned capture has one owner.
- Diagnostics: none new. A borrowed capture of a variable declared after the closure cannot occur (capture needs the name in scope).
- Not changed: immutable captures stay by-value (they cannot change; narrowed captures keep their narrowed copy).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/hir/src/hir.ms`, `check_expr.ms` | `field_borrows`; env init stores addresses; body wrapper | `hir_test.ms` env layout |
| `compiler/own/src/check.ms` | publish escape fact per `HK_CLOSURE` | existing ownership fixtures |
| `compiler/mir/src/lower.ms`, `verify.ms` | borrowed field layout, get/init | `mir_test.ms` |
| `compiler/emit`, `compiler/emit_cl` | pointer field in env struct | `lang/closures/*` in Debug and Release |

## Alternatives considered

- Do nothing: the nine `closures` fixtures and the closure lines of `question-mark-in-place-edge-cases` keep failing; the language spec is not met.
- Address stored as `Int` with address-to-int and int-to-address nodes: smallest code, but it hides the type and a stale address looks like data; rejected by the project lead's direction.
- Write changed values back to the maker after each call: wrong for readers called later and for recursion; adds hidden copies.
- Box every captured `var` on the heap: adds an allocation and a free per variable for the common non-escaping case, a perf loss against the C compiler.
