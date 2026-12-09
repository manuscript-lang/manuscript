# Shared values

* Status: **Proposed** (2026-12-09, checked against `f5faa501`). This is a spike: no compiler or runtime code is written. It changes the memory model, so it waits for the owner.
* Authors: Claude, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: Chinmay, 2026-12-09:
  - "what it would take to support a Rc/Arc in manuscript, this is design proposal/spike only".
  - On the first draft (plain-data payload, no edit, always-atomic counts): "unnecessarily restrictive ... data restricting, no function, unnecessary promotion to atomic, how can we do this cleanly".
  - The design below follows Fable's recommendation for "the best Rc experience".
* Conflicts: the standing rule "one owner per value, no refcounting" ([standing rules](../wiki/repository/standing-project-rules-from-the-owner.md)); see Open question 1.
* Review: a skeptical reviewer rejected the first draft. Its findings that still apply are folded in: the bounded-drop bug, equality by identity, understated lowering, and thin do-nothing evidence.

## Summary

- Problem: when several owners keep one big value, each owner needs its own deep `.clone()`.
- Change: one stdlib type, `Shared[T]`. It behaves like `T`, but its `.clone()` is O(1). It allows any payload and copies on write. A count is plain until the value crosses a thread. There are no weak links.
- Decision requested: allow this one counted type.

## Motivation

- Measured (`ms build`, Release, 4-core Xeon VM, `f5faa501`): a 20k-entry `Config` (`Map[String, List[Int]]` plus `List[String]`) is cloned into 64 `Worker` records (`shared-ownership-spike/clone-cost.ms`, in the project files). That takes 105 ms (median of 3), and peak RSS is 155 MB against 13 MB for one copy.
- Borrowing does not cover holders that outlive the scope: records kept in a list, a promise a function returns (it owns its captures), or one snapshot sent to many pipes.
- Not shown yet: a workload in this repository that needs this. The case above is synthetic. Stage 1 starts by measuring a real one, such as a large value that `tools/ms1` or `bench/` deep-clones and keeps.

## Proposed solution

```manuscript
import Shared from "@std/core.ms"

cfg := Shared(Config(port: 8080, hosts: ["a"]))
other := cfg.clone()               // +1 count, no copy
n := other.get().hosts.length()    // a borrow

fn add_host(var cfg Shared[Config], h String) Void {
    var c = cfg.edit()             // sole holder: in place; shared: copy first, then change
    c.hosts.append(h.clone())
}
```

## Detailed design

### API (`src/stdlib/core/core.ms`)

```manuscript
export extern type Shared[T]                 // `Shared(value)` moves `value` into a new cell
fn Shared[T].clone() Shared[T]               // +1 count, for any T
fn hold Shared[T].get() &T                   // read
fn var hold Shared[T].edit() &T              // T Clonable: in place if sole holder, else copy first
fn var hold Shared[T].unique() &T?           // in place if sole holder, else null; any T
```

- **Value semantics.** No holder ever sees another holder's change. `edit` on a shared cell copies the payload one level deep: nested `Shared` fields copy by count. Then it points this holder at the copy. So `Shared[T]` behaves like `T`, `.clone()` keeps its meaning, and the rule that concurrent code never changes a shared value still holds. Shared mutable state stays one owner plus a pipe; `Shared` makes that owner's snapshots free to send.
- **Any payload.** Closures, interface values and resources are allowed, and `Shared[T]` is `Clonable` for every `T`. A resource closes when its last holder drops, on the thread that drops it. `close()` is a `move` method, so it cannot be called through a holder; `var` methods go through `unique()`.
- **Equality, hash, printing and JSON** behave as `T`'s do, with a same-cell fast path for equality. Decoding JSON builds new cells. There is no identity comparison and no `count()`.
- **Borrows.** `get()` and `edit()` are `hold` results: the holder cannot move, drop or be reassigned while the borrow lives.

### Cycles

- **The argument.** To store `s` inside its own value, you need in-place access to that value, which needs `s` to be the sole holder. If `s` is the sole holder, no other holder exists to store. So `edit` and `unique` alone build only DAGs, and there is no `Weak`.
- **Checker hole (precondition).** Today the owner can be read while a `var` borrow of it is live. With a stub, `var n = s.edit()` followed by `n.next = s.clone()` passes `ms check` (`shared-ownership-spike/edit-builds-cycle.ms`). The fix is in `src/compiler/own/borrows.c`: an owner is unusable while a `var` borrow of it is live, as [references](../../documentation/core-language/types/references.md) already says ("many readers or one writer").
- **Gap.** Stored closures may call `var` methods on resources they own, and are callable through a shared borrow. With a stub, a `Holder { run fn(move Shared[Holder]) Int }` whose closure owns a pipe's `WriteStream` passes `ms check` with `s.get().run(s.clone())`. That puts the cell into a queue its own value reaches (`shared-ownership-spike/closure-pipe-cycle.ms`). The type `fn(...)` does not say what a closure owns, so no static rule can catch it without a new effect on function types.
- **Proposed answer.** Accept this rare leak. Debug builds count live cells and report any left at exit. `ms test` fails on a report. Back links stay `List` + `Int` indexes ([graphs and cycles](../../documentation/core-language/types/graphs-and-cycles.md)).

### Counting

- **Cell:** `{MsObj header, count, desc, payload}`, an `MS_KIND_SHARED` object like closures (`src/base/desc.h:24`). The existing clone and drop glue in both backends reaches it, so no backend code is needed. That last claim is a hypothesis.
- **Marked counts** (Fable's pick):
  - A count is plain until the cell crosses a thread, and atomic for life after that.
  - Crossings happen only at three runtime entries: `msrt_promise_start*` (the closure, borrowed captures included), `msrt_promise_put`, and `msrt_pipe_write` (`promise.h:158-164`, `pipe.h:11`).
  - Each of these walks the value and marks cells, stopping at cells already marked. The walk is skipped when the compiler knows the type holds no `Shared` (a descriptor flag).
  - Closures need a mark entry for their captures; that is new MIR glue, shared by both backends.
- **Biased counts** (runner-up):
  - The cell records its owner thread. The owner uses a plain count, and other threads use a second, atomic count, merged through the owner's queue (Choi et al. 2018; CPython's free-threaded build).
  - This needs no walk and no compiler work.
  - The costs: frees and closes that happen off the owner thread are deferred to the owner, `edit` cannot know a cell is unique off-thread, and threads that exit need care on three platforms.
- **Runtime fixes either way:**
  - `msrt_obj_drop` parks deep objects by overwriting their `clone` slot before their drop runs (`alloc.c:125`). That breaks a counted object that survives. A counted object must decrement first and park only at zero.
  - Equality and hash need `T`'s descriptor (today `shared_equal` compares pointers, `desc.c:149`), which takes a generic object class in `mir_data.c:804` and `lower_types.c:238`.

## Measured benefit

C model of the count only (`clang -O2`, `shared-ownership-spike/bench_small.c`, `brc.c`). A path-copying persistent tree: 1M inserts into 10k keys, keeping every 1000th version. Every insert changes a count on each node along the path, which is the worst case. Median of 5:

| Count | Tree | Clone+drop, one thread |
| --- | --- | --- |
| plain | 831 ms | 0.7 ns |
| always atomic | 1049 ms (+26%) | 14 ns |
| marked | 917 ms (+10%) | 0.8 ns |
| biased | see note | 0.8 ns |

- A rerun pinned to one core (15 runs each, median) gave plain 1021 ms, atomic 1055, marked 819, biased 1229 (its node is 48 bytes, not 32). This VM cannot separate the four on the tree. The robust number is the tight loop: atomic costs about 14 ns per clone and drop, the other three under 1 ns. Choosing between marked and biased needs a quiet machine and a matched Rust `Rc`/`Arc` port.
- Hypothesis: borrow-by-default code changes counts only at `.clone()` and drop, far below this tree.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `alloc.c` | cell, mark, eq/hash; park only at zero | ctest: counts, 4-thread clone/drop, 10k-deep chain with an outside holder |
| `src/compiler/own` | owner unusable during a `var` borrow | reject fixture: `edit` then `clone` |
| `src/compiler/lower`, `src/compiler/mir` | generic object class, mark glue, shape hook | `--emit mir` fixture; `==`, hash, print, JSON |
| `src/stdlib/core/core.ms` | `Shared[T]` and docs | conformance: accept, run, unique on a shared cell |
| runtime Debug | live-cell report at exit | fixture: the closure-pipe cycle is reported |
| docs, wiki | references.md, graphs-and-cycles.md, standing rules, `concurrency-is-promises-and-pipes-only.md` | `docs-check` |

## Alternatives considered

- **Do nothing.** Keep `.clone()` and indexes. No real repository case has been measured yet.
- **Read-only, plain data, always atomic** (first draft). Rejected by the owner as too restrictive.
- **Rc and Arc as two types.** Every signature would pick a thread policy. One type with runtime-chosen counting is one concept.
- **`Weak[T]`.** It is identity-based and fights copy-on-write: after a copy, children point at the stale parent. The only cycle left (closures owning resources) is better caught by the Debug report.
- **Shared mutation (a cell or lock type).** That reverses "changes travel over a pipe to one owner". Out of scope.

## Stages

1. A real workload and its measurement; the checker fix; the runtime cell with the drop fix; the counting choice re-measured. Gate: `make verify`, the leak check, the 4-thread and deep-chain tests.
2. The stdlib API, mark glue, print and JSON, the Debug report, docs and wiki. Gate: `make verify-full`.

## Open questions

1. **Allow one counted type?** Recommendation: yes, rewording the rule to "one owner per value; `Shared[T]` is the one counted type, and it behaves like `T`".
2. **Marked or biased counts?** Recommendation: marked, because uniqueness and drops stay exact and immediate. Unless the quiet re-measure shows marking walks cost more than biased merges.
3. **Accept the closure-owns-resource cycle with a Debug report, or add an effect on function types?** Recommendation: the report. The effect would be a new language feature for a rare case.
4. **Reuse the name `Shared`** from the deleted lock box? Recommendation: yes.
