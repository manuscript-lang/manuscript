# Module constants are static data

* Status: **Implemented** (2026-12-09)
* Authors: [Claude](https://claude.ai/code), for [chinmaymk](https://github.com/chinmaymk)
* Implementation: the PR that adds this file
* Issue: #8637
* Direction: constants have no initialization order, no startup side effects and no shared module state (owner decision, recorded in `design/wiki/language/module-level-constants-are-use-site-evaluations-not-stored-v.md`); 2026-12-09, "go with Fable's recommendation".

## Summary

- Problem: a module constant list or map is rebuilt at every use.
- Change: a list or map of literals is laid out once by the compiler as read-only data. Uses borrow it; an owner copies it.
- Decision requested: none; the owner approved this design.

## Motivation

`lower_constant` lowers the initializer again at each use, so this allocates and fills 300 entries per call:

```manuscript
BY_KEY := {823: 0, 830: 1, ...}      // 300 Int keys
fn find(k Int) Int? { return BY_KEY.get(k) }
```

6 million lookups took 21.8 s, against 51 ms for the same table as a `match` (issue 8637). Only an all-Int-literal list read by index was already static (`MOP_ListConstView`).

## Proposed solution

Keep "no init order, no startup work, no shared state" by moving the work to compile time, not to a runtime initializer. After the change the same 6 million lookups, plus 6 million reads of a 300-string list, take 0.13 s including the build.

## Detailed design

- **Recipe.** `lower_const.c` reads the initializer into int64 words (`MirListConst`): a scalar is its bits, a String its string id, a list or map its count followed by its children. Nested constants are followed through names. Operators (Int `+ - * / % & | ^ << >> >>>` and `~` where the run time would not fault, Float `+ - * /`, unary `-`, string `+`) and f-text holes of constant String, Int or Bool are folded at compile time. Optionals (of String, scalars, lists, maps) and payloadless cases are written as the leaves the code generators build (`mir_data_const.c`: none is zeros, or the none word for `String?`; a boxed alternative points at its shared unit block). Anything else (an Int operation that would fault, a map key that is not Int or String, a case with a payload) is not encoded and keeps the old per-use evaluation.
- **Op.** `MOP_ConstView` replaces `MOP_ListConstView`. A list yields `(ptr, len, 0)`, a view with capacity 0 as before. A map yields the seven words of its `MsMap` header, loaded from the image.
- **Data.** `mir_data.c` lays the recipe out: element arrays, long strings (existing literal symbols), nested lists, and for maps the entries and index built by the runtime's own table code (`ms_table_*`) with the runtime's hashes, so lookups probe it like any map. Both back ends print the same symbols; only the op's emit differs.
- **Ownership.** The result is a borrow (`result_is_borrow`), so nothing drops it. A name read that takes ownership (`var xs = NAMES`) clones, keeping the documented "a constant is always fresh" behavior without a hidden copy error.
- **Caches.** Hashing of the recipe words feeds the symbol names and CGU cache keys.

## Alternatives considered

- Eager init at start-up or lazy once-init: adds writable globals, ordering and cross-thread state that the owner ruled out.
- Hoisting the build per function: still rebuilds per call.

## Testing

`tests/lang/lists/constant-collections-are-static-data.ms` covers lists, maps with Int and String keys, long strings, nested lists, floats, bools, sized ints, a repeated key, clones and owned uses, on both back ends.
