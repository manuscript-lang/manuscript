# Shared values

* Status: **Accepted and implemented** (2026-12-12, updated 2026-12-21, approved by owner).
* Authors: Claude & Antigravity, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: `src/stdlib/shared.ms`, `src/runtime/core/shared.c`, `src/tooling/lint_shared.c`, `tests/lang/stdlib/shared.ms`
* Direction: Chinmay, 2026-12-09, 2026-12-12, & 2026-12-21:
  - "what it would take to support a Rc/Arc in manuscript".
  - On the first draft (plain-data payload, no edit, always-atomic counts): "unnecessarily restrictive ... data restricting, no function, unnecessary promotion to atomic, how can we do this cleanly".
  - On review of PR #8894 (2026-12-12): approved `Shared[T Clonable]` (forbidding `Closeable` resources so `close()` is never silently skipped), `take()`, `equals()`, `hash()`, and `MSL163` lint against `Shared[Scalar]`.
  - On pre-release API review (2026-12-21): dropped transparent auto-deref and free-standing `borrow`/`edit`/`take`/`is_unique` in favor of an explicit, method-only API (`shared(v)` to construct; `.get()`, `.edit()`, `.take()`, `.is_unique()` as methods on `Shared[T]`).
* Precondition: the checker fix "no read of an owner during its `var` borrow" (PR #8890), which closes the one way `.edit()` could build a cycle.

## Summary

- Problem: when several owners keep one big value, each needs its own deep `.clone()`.
- Change: one stdlib type, `Shared[T Clonable]` (`@std/shared.ms`). Its `.clone()` adds an owner in O(1), `.get()` borrows `&T` read-only, `.edit()` copies on write, and `.take()` moves out in O(1) when unique. `Shared[T]` implements `Equal`, `Comparable`, `Hashable`, `Stringable`, and `Data` (`MS_SHAPE_SHARED` for JSON stringify and parse), with zero transparent auto-deref magic in the type checker and a 16-byte header using a non-atomic single-threaded fast path that transitions monotonically to atomic counting when a second thread spawns.

## Motivation

- Measured (`ms build`, Release, 4-core Xeon VM): a 20k-entry `Config` cloned into 64 `Worker` records takes 105 ms, and peak RSS is 155 MB against 13 MB for one copy (`clone-cost.ms` in the project files).
- Borrowing does not cover holders that outlive the scope: records kept in a list, a promise that owns its captures, one snapshot sent to many pipes.

## Proposed solution

```manuscript
import Shared, shared from "@std/shared.ms"

fn add_host(var cfg &Shared[Config], host String) Void {
	var c = cfg.edit() // sole owner: in place; otherwise copy first
	c.hosts.append(host)
}

cfg := shared(Config(port: 8080, hosts: ["a"]))
var mine = cfg.clone() // +1 owner, no copy
add_host(mine, "b") // mine copies; cfg still has one host
n := cfg.get().hosts.length() // explicit read borrow
```

## Detailed design

### API (`src/stdlib/shared.ms`)

```manuscript
export opaque type Shared[T Clonable] { cell Ptr[UInt8]? }

export fn shared[T Clonable](value T) Shared[T] // moves value into a new block

// Container methods on Shared[T]
fn hold Shared[T].get() &T // read-only borrow
fn Shared[T].is_unique() Bool // exact on every thread
fn var hold Shared[T].edit() &T // in place if unique, else copy first
fn move Shared[T].take() T // moves out in O(1) if unique on any thread, else clones

// Protocol methods on Shared[T]
fn Shared[T].clone() Shared[T] // +1 owner
fn move Shared[T].drop() Void // the last owner drops the value immediately
fn Shared[T Equal & Clonable].equals(other &Shared[T]) Bool // value equality
fn Shared[T Comparable & Clonable].compare(other &Shared[T]) Int
fn Shared[T Hashable & Clonable].hash() Int
fn Shared[T Stringable & Clonable].to_string() String
```

- **Explicit method-only API, no auto-deref.** `Shared[T]` is a normal type like `List[T]`, `Map[K, V]`, and `Promise[T]`: you only import `Shared, shared` and call `.get()`, `.edit()`, `.take()`, `.is_unique()` with dot syntax. There is no method shadowing (`m.get().get("k")` is unambiguous), no special-case deref coercion in the type checker, HIR, or lowering, and every boundary between the shared handle and the inner value is visible at the call site.
- **Read-only `.get()` enforcement.** Even on a `var` `Shared[T]` binding, `hir_own_check.c` marks the borrow returned by `Shared[T].get()` as read-only (including for plain copy records like `Point`), rejecting `cfg.get().port = 9`, `cfg.get().hosts.append("x")`, `var hs = cfg.get().hosts`, etc., with a diagnostic pointing to `cfg.edit()`. Passing `Shared[T]` where `&T`, `var &T`, or `T` is expected gives a hint pointing to `.get()`, `.edit()`, or `.take()` / `.get().clone()`.
- **Value semantics & `Data`.** No owner sees another owner's change. `Shared[T]` satisfies `Data` whenever `T` satisfies `Data`, represented by `MS_SHAPE_SHARED` in the runtime type-shape metadata so both `json.stringify` and `json.parse` work without special hooks.
- **Any `Clonable` payload.** Data, collections, functions/closures (`MS_TY_FUNCTION`) and non-`Closeable` interfaces (`MS_TY_CONTRACT`) are all `Clonable` and allowed. `Closeable` resources (such as `Pipe` or user types with `close()`) and look records (`&T` fields) are rejected at compile time because `Closeable.close()` runs at lexical scope exit, not through `MsTypeDesc->drop`, and resources stay single-owner.
- **Agent lint (`MSL163`).** Warns when `shared(x)` wraps a plain scalar (`Int`, `Bool`, `Float`, etc.), which already copies in registers without heap allocation.

### Counting: 16-byte header with single-threaded non-atomic fast path (`src/runtime/core/shared.c`)

- A block is a 16-byte head (`desc`, `_Atomic int64_t count`) followed by the value.
- **Single-threaded fast path:** `src/runtime/sys/thread.c` maintains a monotonic flag `sys_multithreaded` (0 at startup, published to 1 with `memory_order_release` in `ms_sys_thread_spawn` before `uv_thread_create_ex`, while `start.c` uses `ms_sys_thread_spawn_main` for the sole `runtime_thread`). While `!ms_sys_is_multithreaded()`, `retain`/`release`/`unique` use plain relaxed loads and stores with zero atomic RMW instructions.
- **Multi-threaded atomic path:** once any second thread is spawned, both parent and child observe `ms_sys_is_multithreaded() == true` via thread-creation happens-before, and all subsequent operations use atomic counting — with an `atomic_load(acquire) == 1` fast path in `release()` that skips `atomic_fetch_sub` when dropping a unique owner. This preserves exact cross-thread `is_unique()`, O(1) `take()`, immediate drops on any thread, 16-byte headers, and zero isolate coupling.
- Deep chains drop through the runtime's bounded drop queue (`msrt_drop_enter`), so a 30M-node chain drops without stack growth.

### Cycles

- To store `s` inside its own value you need in-place access, which needs `s` to be the only owner. Then no other owner exists to store. So `.edit()` builds only DAGs, given PR #8890 (before it, `var n = s.edit(); n.next = s.clone()` passed the checker).
- Forbidding `Closeable` resources closes direct `Pipe` cycles (`Shared[Pipe[...]]`).
- **Remaining gap.** A stored closure that owns a `Pipe` writer can still be called through `.get()`: `s.get().run(s.clone())` puts `s` into a queue its own value reaches. The type `fn(...)` does not say what a closure owns, so no static rule catches it. Accepted as rare; a later Debug live-block report names it.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `shared_unit.c`, `src/runtime/sys/thread.c`, `sys.h`, `src/runtime/entry/start.c` | 16-byte count with single-thread non-atomic fast path, monotonic MT transition, unique-drop fast path, `free_shell`, iterative drop | `shared_unit` (single-thread, MT transition, cross-thread unique + immediate drop + take, 8-thread stress, NULL release, valgrind) |
| `src/stdlib/shared.ms`, `internal/abi/runtime.ms` | `Shared[T Clonable]`, `shared(v)`, container methods `.get()`/`.edit()`/`.take()`/`.is_unique()`, protocol methods `clone`/`drop`/`equals`/`compare`/`hash`/`to_string` | `tests/lang/stdlib/shared.ms` (20 tests, stats leak-check Debug + Release) |
| `src/abi/shape.h`, `src/runtime/std/shape.c`, `src/compiler/mir/mir_data.c`, `src/compiler/lower/lower_types.c`, `src/stdlib/data/json/*.ms` | `MS_SHAPE_SHARED` for JSON stringify and parse | `tests/lang/stdlib/shared.ms`, `shape_unit` |
| `src/compiler/check/` (`builtins.def`, `types.c`, `diagnose.c`), `hir/hir_own_check.c` | `MS_BUILTIN_Shared`, `Data`, read-only `.get()` enforcement, `.get()`/`.edit()`/`.take()` mismatch hints | `shared-rejects-resource.ms`, `shared-direct-mutation.ms`, `shared-direct-mutation-types.ms`, `tests/lang/stdlib/shared.ms` |
| `src/tooling/lint_shared.c`, `lint_rules.c`, `lint.c`, `lint.h` | `MSL163` warning on `Shared[Scalar]` | `tests/commands/check/lint-shared-scalar` |
| `tests/lsp/aliases`, `tests/commands/search/no-args` | module and exports listed | recorded |

## Alternatives considered

- **Transparent read-borrowing (`MS_CONV_SHARED_BORROW`) + free-standing `edit(s)`/`borrow(s)`/`take(s)`/`is_unique(s)`.** Required compiler auto-deref across fields, methods, indexing, `for`, calls, `match`, and `&T` arguments, forced a mixed API (`.clone()` as a method vs `edit(s)`/`take(s)` as free functions that had to be imported separately), and created subtle boundaries where `Shared[T]` acted like `T` for reads but not writes. Replacing it with explicit `.get()`/`.edit()`/`.take()`/`.is_unique()` methods eliminates all auto-deref complexity and matches the rest of Manuscript's stdlib.
- **Always-atomic counts without a single-threaded fast path.** Paid atomic RMW overhead even in single-threaded programs (where Manuscript spawns no worker threads). The monotonic `ms_sys_is_multithreaded()` check eliminates all atomic RMWs in single-threaded programs while keeping exact cross-thread uniqueness and immediate drops in multi-threaded programs.
- **Biased counts with isolate mail (shipped in PR #8894).** Caused spurious deep copies on cross-thread move-then-`edit`/`take`, deferred drops until the creator isolate drained mail, doubled header size (32B vs 16B), and coupled `shared.c` to isolate tokens and mail.
- **Unbounded `Shared[T]` allowing `Closeable` resources.** Silently skipped `Closeable.close()`, broke single-owner resource guarantees, and allowed direct `Pipe` cycles.
- **Separate `Rc`/`Arc` types; `Weak[T]` (fights copy-on-write).**
