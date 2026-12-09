# Shared values

* Status: **Proposed** (2026-12-09, checked against `f5faa501`). Spike only: no compiler or runtime code is written. Changes the memory model, so it waits for the owner.
* Authors: Claude, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: Chinmay, 2026-12-09: "what it would take to support a Rc/Arc in manuscript, this is design proposal/spike only". Conflicts with the standing rule "one owner per value, no refcounting" ([standing rules](../wiki/repository/standing-project-rules-from-the-owner.md)); see Open question 1.
* Review: a skeptical reviewer rejected the first draft (a cycle through the `Data` bound, a bounded-drop bug, identity equality, understated lowering, a hidden copy in `take`, thin do-nothing evidence). This draft fixes or states each.

## Summary

- Problem: a big read-only value that several owners keep must be deep-cloned per owner.
- Change: one stdlib type `Shared[T]`: read-only, atomically counted, `.clone()` adds a count. Plain-data payload and no in-place change, so no cycles and no weak links.
- Decision requested: allow this one counted type, or keep the rule.

## Motivation

- Measured (`ms build`, Release, 4-core Xeon VM, `f5faa501`): cloning a 20k-entry `Config` (`Map[String, List[Int]]` plus `List[String]`) into 64 `Worker` records (`shared-ownership-spike/clone-cost.ms`) takes 105 ms (median of 3); peak RSS is 155 MB against 13 MB for one copy.
- Borrowing does not cover holders that outlive the scope: records kept in a list, a promise a function returns (it owns its captures), one value sent to many pipes.
- Not shown yet: a workload in this repository that needs it. The case above is synthetic. Structured promises already read across threads without copies, `serve` handlers borrow their captures, and graphs use `List` + `Int` indexes. Stage 1 must find and measure a real case (for example a large value deep-cloned and kept in `tools/ms1` or `bench/`).
- Non-goals: shared mutable state (stays a pipe to one owner); graphs with back links (stay indexes, [graphs and cycles](../../documentation/core-language/types/graphs-and-cycles.md)).

## Proposed solution

```manuscript
import Shared from "@std/core.ms"

config := Shared(Config(name: "prod", limits: [1, 2, 3]))
for i in 0..64 {
    workers.append(Worker(id: i, config: config.clone()))  // O(1): one more count
}
n := workers[0].config.get().limits.length()  // a borrow, no count change
bigger := Shared(with_limit(config.get().clone(), 4))  // a change is a visible deep clone
```

Verified: passes `ms check` and runs against a stub `type Shared[T Data] { value T }` with the methods below (`shared-ownership-spike/api-stub.ms`).

## Detailed design

### API (`src/stdlib/core/core.ms`)

```manuscript
// A read-only value with several holders. `.clone()` adds a holder in O(1); the value
// is dropped when the last holder is. Reads borrow. No holder ever sees a change.
export extern type Shared[T]           // built as `Shared(value)`, moving `value` into a cell

fn hold Shared[T].get() &T             // borrows the value; the holder stays alive meanwhile
fn Shared[T].clone() Shared[T]         // one more holder, same value
```

- No `take`, no in-place edit, no `count()`, no identity compare, no weak link. Without them a holder cannot tell a shared value from a deep copy, so `.clone()` keeps its meaning (an independent value); only its cost changes.
- `Shared[T]` is `Clonable` always, and `Data`, `Equal`, `Hashable` when `T` is. Equality, hash, printing and JSON go through the value; decoding JSON builds new cells, so sharing is not kept across encode and decode.

### Rules

- **Payload is plain.** A new derived check walks every field and case and rejects functions, interface values, opaque types, resources and handles; native types marked `// ms: data` (`Bytes`, `BigInt`, `Decimal`, `IpAddress`: immutable values) and nested `Shared` are accepted. Unlike `Data` (`src/compiler/check/types.c:508`), it ignores a `to_json` method: the reviewer showed `to_json` lets a `Holder { run fn() Int }` pass `Data`, and its closure can hold a pipe that queues the cell itself. Diagnostic: `Shared[Holder] needs plain data; field run is fn() Int, a function`.
- **No cycles.** Plain payloads hold no closure, pipe or handle; a cell's value exists before the cell and nothing writes into a cell afterwards, so no cell can reach itself. A child cell exists before its parent.
- **Why no in-place edit.** Measured with a stub `fn var hold Shared[T].edit() &T`: the checker accepts `var n = s.edit()` then `n.next = s.clone()`, because reading the owner during a `var` borrow is allowed (`shared-ownership-spike/edit-builds-cycle.ms`). That is a cycle.
- **Ownership is unchanged.** `Shared` moves at its last use and borrows by default; `get()` is a `hold` result, so the holder cannot move or drop while the borrow lives.
- **Threads.** Counts are atomic, so a holder may be cloned or dropped on any thread, including in a promise that only borrows it. This adds one kind of cross-thread state (a count per cell, no locks). Readers need no lock: nothing changes. The last drop frees on whatever thread runs it; mimalloc frees across threads (`src/base/alloc.c:85`).

### Runtime and lowering

- Cell: `{MsObj header, _Atomic uint64 count, const MsTypeDesc *desc, payload}`, an `MS_KIND_SHARED` object like closures and handles (`src/base/desc.h:24`). Clone is `fetch_add(relaxed)`; drop is `fetch_sub(acq_rel)` and, at zero, `desc->drop(payload)` then free. New layout; `MsRefBox` (`alloc.c:146`) wraps a C pointer and is not reused.
- Runtime entries in `src/runtime/core/shared.c`: `msrt_shared_new`, `msrt_shared_get`, `msrt_shared_eq`, `msrt_shared_hash` (eq and hash through the payload descriptor; without them `shared_equal` compares pointers, `src/base/desc.c:149`).
- Bounded drop fix (required): past depth 4096, `msrt_obj_drop` parks an object by overwriting its `clone` slot before the object's own drop runs (`alloc.c:125`), which breaks a counted object whose count stays above zero. Counted objects decrement first and park only at zero, or the pending list gets its own link. `MsRefBox` has the same latent hazard.
- Lowering, MIR and checker work (understated in the first draft; stage 1 verifies):
  - a generic native object class so `Shared[T]`'s descriptor glue reaches `T`'s descriptor (a generic `extern type` lowers to `MIR_OBJ_HANDLE`, `lower_types.c:238`; eq/hash glue exists only for `MIR_OBJ_VALUE` and custom types, `mir_data.c:804`);
  - a shape hook for printing and JSON through `T` (`mir_data.c:537`);
  - derived bounds conditional on `T` (`// ms: data` is unconditional today, `types.c:505`; `Clonable` via `declares_clone`, `types.c:631`);
  - ownership passes (`src/compiler/own`) treat it as an owned non-plain handle (`mir_module.c:396`), as wanted.
  - Hypothesis: no new MIR op and no code in either backend, since clone and drop already go through `MS_KIND_SHARED`.

## Measured benefit

C model of the count only, not Manuscript code (`clang -O2`, same machine; `shared-ownership-spike/bench_small.c`). Path-copying persistent tree, 1M inserts into 10k keys, every 1000th version kept, median of 5:

| Count | Tree | Clone+drop, one thread | 4 threads, one cell |
| --- | --- | --- | --- |
| plain | 831 ms | 0.7 ns | n/a |
| atomic | 1049 ms (+26%) | 14 ns | 145 ns |
| marked (atomic only after crossing threads) | 917 ms (+10%) | 0.8 ns | 240 ns |

- The tree changes a count per node per insert, the worst case. With 100M keys cache misses dominate and the three are within noise (3.75 s to 3.96 s).
- Hypothesis: borrow-by-default code changes counts only at `.clone()` and drop, far below the tree. Not measured: matched Rust `Rc`/`Arc` ports and a deep-copy persistent tree in Manuscript.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `alloc.c` | cell, eq/hash; bounded drop parks only at zero | ctest: counts, 4 threads clone/drop, a 10k-deep chain with an outside holder |
| `src/compiler/check` | plain-payload check; derived bounds from `T` | reject fixtures: `fn` field, `to_json` escape, resource |
| `src/compiler/lower`, `src/compiler/mir` | generic object class, desc eq/hash, shape hook | `--emit mir` fixture; `==`, hash, print, JSON round trip |
| `src/stdlib/core/core.ms` | `Shared[T]` declarations, docs | conformance: accept, run |
| docs, wiki | references.md "Sharing a value", graphs-and-cycles.md, standing rules, `concurrency-is-promises-and-pipes-only.md` (lists `Shared` as deleted) | `docs-check` |
| leak check | 64 holders, a 1M-node chain, promises on 4 threads | `tools/leak-check.ms` |

## Alternatives considered

- **Do nothing.** Keep `.clone()` and indexes. Costs 143 MB in the synthetic case; no real repository case is measured yet, which is the strongest argument for it.
- **Rc and Arc as two types.** Every signature picks a thread policy and a value cannot pass between them; one type is one concept.
- **Marked counts, one type.** +10% instead of +26% on the worst case, but every promise capture (borrowed ones too) and pipe send must walk the value to mark cells, and contention is worse. The follow-up if a real workload shows counts above about 10% of run time.
- **`take()` that moves out when unique and clones when shared.** A copy the call site does not show, against "no implicit copies". `take() T?` cannot fall back: the holder is already moved.
- **In-place copy-on-write `edit()`.** Builds cycles the checker accepts (above).
- **`Data` as the bound.** `to_json` lets closures and pipes in (reviewer repro).
- **A built-in like `List`.** More compiler code for the same behavior.

## Stages

1. Find and measure a real workload that needs this; then runtime cell, bounded-drop fix and lowering. Gate: `make verify`, leak check clean, the 4-thread and deep-chain tests.
2. Stdlib API, plain-payload check, print/JSON, fixtures, docs and wiki. Gate: `make verify-full`.

## Open questions

1. **Allow one counted type?** It reverses "no refcounting" for `Shared` only and adds a per-cell count as cross-thread state. Recommendation: yes, but only once stage 1 shows a real workload; the rule would read "one owner per value; `Shared[T]` is the one counted, read-only exception".
2. **Atomic counts while "as fast as C" is a goal?** Recommendation: atomic in v1 (simple, no marking walk); move to marked counts if the stage 1 workload shows the cost.
3. **Reuse the name `Shared`?** The deleted lock box had it. Recommendation: reuse; the new type has no lock, and the wiki page listing it as deleted changes in the same PR.
