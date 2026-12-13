# Shared values

* Status: **Accepted and implemented** (2026-12-12, approved by owner).
* Authors: Claude & Antigravity, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: `src/stdlib/shared.ms`, `src/runtime/core/shared.c`, `src/tooling/lint_shared.c`, `tests/lang/stdlib/shared.ms`
* Direction: Chinmay, 2026-12-09 & 2026-12-12:
  - "what it would take to support a Rc/Arc in manuscript".
  - On the first draft (plain-data payload, no edit, always-atomic counts): "unnecessarily restrictive ... data restricting, no function, unnecessary promotion to atomic, how can we do this cleanly".
  - On review of PR #8894 (2026-12-12): approved `Shared[T Clonable]` (forbidding `Closeable` resources so `close()` is never silently skipped), `take()`, `equals()`, `hash()`, and `MSL163` lint against `Shared[Scalar]`.
* Precondition: the checker fix "no read of an owner during its `var` borrow" (PR #8890), which closes the one way `edit` could build a cycle.

## Summary

- Problem: when several owners keep one big value, each needs its own deep `.clone()`.
- Change: one stdlib type, `Shared[T Clonable]` (`@std/shared.ms`). Its `.clone()` adds an owner in O(1). Free-standing `edit(s)` copies on write and `take(s)` moves out in O(1) when unique, so `Shared[T]` behaves like `T` (`equals`/`hash`/`to_string`/`Data` included) with transparent read-borrowing, zero method conflicts with `T`, and a 16-byte header using a non-atomic single-threaded fast path that transitions monotonically to atomic counting when a second thread spawns.

## Motivation

- Measured (`ms build`, Release, 4-core Xeon VM): a 20k-entry `Config` cloned into 64 `Worker` records takes 105 ms, and peak RSS is 155 MB against 13 MB for one copy (`clone-cost.ms` in the project files).
- Borrowing does not cover holders that outlive the scope: records kept in a list, a promise that owns its captures, one snapshot sent to many pipes.

## Proposed solution

```manuscript
import Shared, edit, shared from "@std/shared.ms"

fn add_host(var cfg &Shared[Config], host String) Void {
	var c = edit(cfg) // sole owner: in place; otherwise copy first
	c.hosts.append(host)
}

cfg := shared(Config(port: 8080, hosts: ["a"]))
var mine = cfg.clone() // +1 owner, no copy
add_host(mine, "b") // mine copies; cfg still has one host
n := cfg.hosts.length() // transparent read borrow
```

## Detailed design

### API (`src/stdlib/shared.ms`)

```manuscript
export opaque type Shared[T Clonable] { cell Ptr[UInt8]? }

// Free-standing container operations (never shadow T's methods like Map.get)
export fn shared[T Clonable](value T) Shared[T] // moves value into a new block
export fn borrow[T Clonable](hold value &Shared[T]) &T // explicit read borrow
export fn is_unique[T Clonable](value &Shared[T]) Bool // exact on every thread
export fn edit[T Clonable](var hold value &Shared[T]) &T // in place if unique, else copy first
export fn take[T Clonable](value Shared[T]) T // moves out in O(1) if unique on any thread, else clones

// Protocol methods on Shared[T]
fn Shared[T].clone() Shared[T] // +1 owner
fn move Shared[T].drop() Void // the last owner drops the value immediately
fn Shared[T Equal & Clonable].equals(other &Shared[T]) Bool // value equality
fn Shared[T Hashable & Clonable].hash() Int
fn Shared[T Stringable & Clonable].to_string() String
```

- **Transparent read-borrowing (`MS_CONV_SHARED_BORROW`) without method collisions.** Fields (`cfg.port`), read-only/hold methods (`cfg.hosts.length()`, `cfg.first_host()`, `m.get("k")` on `Shared[Map[K, V]]`), callable fields (`hook.run(21)`), and borrowed `&T` / interface parameters (`describe_config(cfg)`, `run_scorer(adder)`) borrow directly through `Shared[T].cell`. Because container operations (`edit`, `take`, `is_unique`, `borrow`) are free-standing functions rather than methods on `Shared[T]`, they never shadow methods on `T` (such as `Map.get` or user-defined `.edit()`/`.take()`). Only protocol methods (`clone`, `drop`, `equals`, `hash`, `to_string`) live on `Shared[T]`. Direct mutation (`cfg.port = 9`, `cfg.hosts.append("x")`, `var h = cfg.hosts`, `cfg.bump()`, passing to `var`/`move` parameters) is rejected with diagnostics pointing to `edit(...)` / `take(...)`.
- **Value semantics & `Data`.** No owner sees another owner's change. `Shared[T]` satisfies `Data` whenever `T` satisfies `Data`, with a zero-allocation JSON shape hook in `lower_types.c` (`shared_json_hook`) writing directly through `cell`.
- **Any `Clonable` payload.** Data, collections, functions/closures (`MS_TY_FUNCTION`) and non-`Closeable` interfaces (`MS_TY_CONTRACT`) are all `Clonable` and allowed. `Closeable` resources (such as `Pipe` or user types with `close()`) and look records (`&T` fields) are rejected at compile time because `Closeable.close()` runs at lexical scope exit, not through `MsTypeDesc->drop`, and resources stay single-owner.
- **Agent lint (`MSL163`).** Warns when `shared(x)` wraps a plain scalar (`Int`, `Bool`, `Float`, etc.), which already copies in registers without heap allocation.

### Counting: 16-byte header with single-threaded non-atomic fast path (`src/runtime/core/shared.c`)

- A block is a 16-byte head (`desc`, `_Atomic int64_t count`) followed by the value.
- **Single-threaded fast path:** `src/runtime/sys/thread.c` maintains a monotonic flag `sys_multithreaded` (0 at startup, published to 1 with `memory_order_release` in `ms_sys_thread_spawn` before `uv_thread_create_ex`, while `start.c` uses `ms_sys_thread_spawn_main` for the sole `runtime_thread`). While `!ms_sys_is_multithreaded()`, `retain`/`release`/`unique` use plain relaxed loads and stores with zero atomic RMW instructions.
- **Multi-threaded atomic path:** once any second thread is spawned, both parent and child observe `ms_sys_is_multithreaded() == true` via thread-creation happens-before, and all subsequent operations use atomic counting — with an `atomic_load(acquire) == 1` fast path in `release()` that skips `atomic_fetch_sub` when dropping a unique owner. This preserves exact cross-thread `is_unique()`, O(1) `take()`, immediate drops on any thread, 16-byte headers, and zero isolate coupling.
- Deep chains drop through the runtime's bounded drop queue (`msrt_drop_enter`), so a 30M-node chain drops without stack growth.

### Cycles

- To store `s` inside its own value you need in-place access, which needs `s` to be the only owner. Then no other owner exists to store. So `edit` builds only DAGs, given PR #8890 (before it, `var n = edit(s); n.next = s.clone()` passed the checker).
- Forbidding `Closeable` resources closes direct `Pipe` cycles (`Shared[Pipe[...]]`).
- **Remaining gap.** A stored closure that owns a `Pipe` writer can still be called through `borrow(s)`: `s.run(s.clone())` puts `s` into a queue its own value reaches. The type `fn(...)` does not say what a closure owns, so no static rule catches it. Accepted as rare; a later Debug live-block report names it.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `shared_unit.c`, `src/runtime/sys/thread.c`, `sys.h`, `src/runtime/entry/start.c` | 16-byte count with single-thread non-atomic fast path, monotonic MT transition, unique-drop fast path, `free_shell`, iterative drop | `shared_unit` (single-thread, MT transition, cross-thread unique + immediate drop + take, 8-thread stress, NULL release, valgrind) |
| `src/stdlib/shared.ms`, `internal/abi/runtime.ms` | `Shared[T Clonable]`, free-standing `shared`/`borrow`/`edit`/`take`/`is_unique`, protocol methods `clone`/`drop`/`equals`/`hash`/`to_string` | `tests/lang/stdlib/shared.ms` (13 tests, stats leak-check Debug + Release) |
| `src/compiler/check/` (`builtins.def`, `types.c`, `exprs.c`, `calls.c`, `diagnose.c`, `facts.h`), `own/` (`own.c`, `borrows.c`), `lower/` (`lower_types.c`, `lower_vtable.c`, `lower_expr.c`, `lower_field.c`) | `MS_BUILTIN_Shared`, `Data` + JSON shape hook, `MS_CONV_SHARED_BORROW` transparent read-borrowing & mutation rejections | `shared-rejects-resource.ms`, `shared-direct-mutation.ms`, `shared-direct-mutation-types.ms`, `shared-move-method-value.ms`, `tests/lang/stdlib/shared.ms` |
| `src/tooling/lint_shared.c`, `lint_rules.c`, `lint.c`, `lint.h` | `MSL163` warning on `Shared[Scalar]` | `tests/commands/check/lint-shared-scalar` |
| `tests/lsp/aliases`, `tests/commands/search/no-args` | new module listed | recorded |

## Alternatives considered

- **Methods `.get()`/`.edit()`/`.take()`/`.is_unique()` on `Shared[T]` (shipped in PR #8989, replaced here).** Shadowed `T`'s own methods — notably `Map.get(key)` on `Shared[Map[K, V]]` — whenever transparent read-borrowing was enabled. Free-standing functions eliminate all collisions with zero additional compiler code.
- **Always-atomic counts without a single-threaded fast path.** Paid atomic RMW overhead even in single-threaded programs (where Manuscript spawns no worker threads). The monotonic `ms_sys_is_multithreaded()` check eliminates all atomic RMWs in single-threaded programs while keeping exact cross-thread uniqueness and immediate drops in multi-threaded programs.
- **Biased counts with isolate mail (shipped in PR #8894).** Caused spurious deep copies on cross-thread move-then-`edit`/`take`, deferred drops until the creator isolate drained mail, doubled header size (32B vs 16B), and coupled `shared.c` to isolate tokens and mail.
- **Unbounded `Shared[T]` allowing `Closeable` resources.** Silently skipped `Closeable.close()`, broke single-owner resource guarantees, and allowed direct `Pipe` cycles.
- **Separate `Rc`/`Arc` types; `Weak[T]` (fights copy-on-write).**
