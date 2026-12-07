# Bound checking in the self-hosted checker

* Status: **Proposed** (2026-12-03, checked against `c857b91a`; skeptical review: approve with changes, applied)
* Authors: [Claude](https://claude.ai/code)
* Implementation: not yet implemented
* Direction: ms1 reaches parity with the C compiler and is better organized than it (owner, this project).

## Summary

- Problem: ms1 never checks a type against a bound, so about 30 conformance cases C rejects pass or give a different error.
- Change: one module, `tools/ms1/hir/src/check_bounds.ms`, decides whether a type satisfies Equal, Comparable, Hashable, Clonable, Data, Numeric or an interface, and words the failure as C does; three call sites use it.
- Decision requested: approve the module boundary, the three sites, and the stage order.

## Motivation

C checks bounds in `src/compiler/check/{bounds,implements,properties}.c`. ms1 has no equivalent: `grep satisf tools/ms1/hir/src` finds one unrelated string.

```ms
fn f() Int {
	s := Set[Float]()      // C: MS3021 Float does not satisfy Hashable; ...
	return [Plain(2)].max().get().value   // C: max requires Plain to be Comparable
}
```

Conformance: 29 expected lines contain `satisfy` (`grep -rh satisfy tests/diagnostics | wc -l`). Examples: `diagnostics/types/not-comparable`, `names/list-max-not-comparable`, `types/data-function`, `types/testdiagnosticfixes-5`.

## Detailed design

**The module.** `check_bounds.ms` imports only the checker state and type helpers. It exports `implements(cx, ty, bound) Bool` and `unsatisfied(cx, ty, bound, alternative) String`, kept apart: C's `ms_check_implements` and `ms_check_unsatisfied_message` (`implements.c`, `bounds.c`, `properties.c`).

Rules, as C has them:

- Equal, Hashable, Clonable are shape properties: a `List` or `Set` has one when its element does, a `Map` when key and value do, a struct or enum when every field and payload does. Own `equals` or `hash` methods decide Equal and Hashable (`decided_by_method`); an own `equals` without `hash` is not Hashable.
- Primitives, Float included, are Equal. Float, BigInt, Timestamp, functions and collections are not Hashable; Regex is neither. Function values are Clonable; a Closeable value is not (`holds_resource_anywhere`).
- Hashable implies Equal; Data or Hashable implies Clonable (`implies_clonable`). A type in progress is not Hashable, and is Equal or Clonable.
- Comparable is not a property: the number types, String and Bool, or shape-match against the interface (`implements.c:425`). Numeric is a type set: `type_set_admits`, worded "is not a member of the type set X; its members are ...".
- Data: `data_walk` finds the blocker (function, interface value, handle, closeable, opaque, Set or Map with a non-String key, unbounded variable) and its field path; the message is `ms_check_data_message`.
- A type variable satisfies a bound it was declared with, compared by identity; an unbounded one satisfies none.
- `unsatisfied` has C's branches in order: type set, Data, Float, collection, Closeable (Hashable), Clonable, own type "give T the methods B declares", other.

No memo at first. If a profile asks for one, it must be stamped by the method-table size as C's is, and kept only outside a cycle.

**The sites.**

1. Written types: C queues a pending bound at `resolve_type_node` and reports all of them after declarations (`resolve.c:377`, `check.c:114`), each failing argument on its own. ms1 queues the same way so the order matches. MS3021 for Hashable, MS3000 otherwise.
2. Calls: `instantiate_method` checks the type arguments; text "use a type that implements it" for written arguments, "pass a type that already implements it" for inferred ones (`instantiate.c:279`). A failed check leaves the callee uninstantiated, so one mistake is one diagnostic (`types/diag-failed-bound-reported-once`); a type that is already invalid is not checked.
3. Members: a method of a built-in generic reads the bounds of its receiver parameters; `report_unknown_member` appends "`max` requires T to be Comparable; ...", and for a type-variable receiver "declare T Comparable on the enclosing function" (`members.c:375`).
4. Default type arguments (`resolve.c:340`): "choose a default that already implements it".

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/hir/src/check_bounds.ms` | new | `hir_test.ms` unit cases per bound |
| `check_expr.ms`, `member_hint.ms` | call the module at the three sites | conformance `--phase check` |
| `tests/selfhost-baseline.txt` | remove fixed lines | new-failures set stays empty |

## Alternatives considered

- Do nothing: leaves the group failing and ms1 accepting programs C rejects.
- Port `properties.c` whole, including `has_marker` reads of stdlib comments: rejected; ms1 reads the markers it needs from the declarations it already holds.
- Check bounds during lowering: too late, the diagnostics would follow the bodies, not C's order.

## Stages

1. `check_bounds.ms` with Equal, Hashable, Clonable, Numeric; site 1 and site 3 for those. Check: `types/testdiagnosticfixes-5`, `testcollectionpreludeandshadowing-9`, `names/list-sum-strings`, `names/testlistparityrejectinvalidcontracts-1`, `types/clone-non-clonable-rejected`.
2. Comparable, Data and site 2. Check: `names/list-max-not-comparable`, `types/not-comparable`, `types/data-function`, `types/data-unbounded`, `types/diag-failed-bound-reported-once`.
3. Site 4 and interface bounds. Check: `types/testdefaulttypeargumentrules-4`, `types/ms3000-int-does-not-satisfy-named-choose-a`. The shape-gap text of `types/shape-interface-mismatch` (MS3001) is a separate port of `ms_check_shape_gap`.
