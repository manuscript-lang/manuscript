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
- Change: one stdlib type, `Shared[T Clonable]` (`@std/shared.ms`). Its `.clone()` adds an owner in O(1). `edit()` copies on write and `take()` moves out in O(1) when unique, so `Shared[T]` behaves like `T` (`equals`/`hash` included). Counts are plain on the thread that made the value and atomic elsewhere, with no marking and no compiler change.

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
n := cfg.get().hosts.length() // a borrow
```

## Detailed design

### API (`src/stdlib/shared.ms`)

```manuscript
export opaque type Shared[T Clonable] { cell Ptr[UInt8]? }
export fn shared[T Clonable](value T) Shared[T] // moves value into a new block
fn Shared[T].clone() Shared[T] // +1 owner
fn move Shared[T].drop() Void // the last owner drops the value immediately
fn hold Shared[T].get() &T // explicit read borrow
fn Shared[T].is_unique() Bool // exact on every thread
fn var hold Shared[T].edit() &T // in place if unique, else copy first
fn move Shared[T].take() T // moves out in O(1) if unique on any thread, else clones
fn Shared[T Equal & Clonable].equals(other &Shared[T]) Bool // value equality (`self.get() == other.get()`)
fn Shared[T Hashable & Clonable].hash() Int
fn Shared[T Stringable & Clonable].to_string() String
```

- **Transparent read-borrowing (`MS_CONV_SHARED_BORROW`).** Fields (`cfg.port`), read-only/hold methods (`cfg.hosts.length()`, `cfg.first_host()`), callable fields (`hook.run(21)`), and borrowed `&T` / interface parameters (`describe_config(cfg)`, `run_scorer(adder)`) borrow directly through `Shared[T].cell` without `.get()`. `Shared[T]`'s own methods (`clone`, `edit`, `take`, `is_unique`, `get`, `equals`, `hash`, `to_string`) take precedence. Direct mutation (`cfg.port = 9`, `cfg.hosts.append("x")`, `var h = cfg.hosts`, `cfg.bump()`, passing to `var`/`move` parameters) is rejected with diagnostics pointing to `.edit()` / `.take()`.
- **Value semantics & `Data`.** No owner sees another owner's change. `Shared[T]` satisfies `Data` whenever `T` satisfies `Data`, with a zero-allocation JSON shape hook in `lower_types.c` (`shared_json_hook`) writing directly through `cell`.
- **Any `Clonable` payload.** Data, collections, functions/closures (`MS_TY_FUNCTION`) and non-`Closeable` interfaces (`MS_TY_CONTRACT`) are all `Clonable` and allowed. `Closeable` resources (such as `Pipe` or user types with `close()`) and look records (`&T` fields) are rejected at compile time because `Closeable.close()` runs at lexical scope exit, not through `MsTypeDesc->drop`, and resources stay single-owner.
- **Agent lint (`MSL163`).** Warns when `shared(x)` wraps a plain scalar (`Int`, `Bool`, `Float`, etc.), which already copies in registers without heap allocation.

### Counting: 16-byte always-atomic blocks (`src/runtime/core/shared.c`)

- A block is a 16-byte head (`desc`, `_Atomic int64_t count`) followed by the value.
- Always-atomic counting eliminates the two silent cliffs of biased refcounting: a sole owner moved to another thread is immediately `is_unique() == true` (so `edit()` and `take()` never spuriously deep-copy), and the last owner on any thread drops the value immediately (never deferred to another isolate's mail queue). It also halves the per-block header from 32 bytes to 16 bytes and removes all isolate coupling from `shared.c`.
- Deep chains drop through the runtime's bounded drop queue (`msrt_drop_enter`), so a 30M-node chain drops without stack growth.

### Cycles

- To store `s` inside its own value you need in-place access, which needs `s` to be the only owner. Then no other owner exists to store. So `edit` builds only DAGs, given PR #8890 (before it, `var n = s.edit(); n.next = s.clone()` passed the checker).
- Forbidding `Closeable` resources closes direct `Pipe` cycles (`Shared[Pipe[...]]`).
- **Remaining gap.** A stored closure that owns a `Pipe` writer can still be called through `get()`: `s.get().run(s.clone())` puts `s` into a queue its own value reaches. The type `fn(...)` does not say what a closure owns, so no static rule catches it. Accepted as rare; a later Debug live-block report names it.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/core/shared.c`, `shared_unit.c` | 16-byte always-atomic count, `free_shell`, iterative drop | `shared_unit` (single-thread, cross-thread unique + immediate drop + take, 8-thread stress, NULL release) |
| `src/stdlib/shared.ms`, `internal/abi/runtime.ms` | `Shared[T Clonable]`, `take`, `equals`, `hash`, `to_string`, externs | `tests/lang/stdlib/shared.ms` (12 tests) |
| `src/compiler/check/` (`builtins.def`, `types.c`, `exprs.c`, `calls.c`, `diagnose.c`, `facts.h`), `modcache/mod_codec.c`, `own/` (`own.c`, `borrows.c`), `lower/` (`lower_types.c`, `lower_vtable.c`, `lower_expr.c`, `lower_field.c`) | `MS_BUILTIN_Shared`, `Data` + JSON shape hook, `MS_CONV_SHARED_BORROW` transparent read-borrowing & mutation rejections | `shared-rejects-resource.ms`, `shared-direct-mutation.ms`, `shared-direct-mutation-types.ms`, `tests/lang/stdlib/shared.ms` |
| `src/tooling/lint_shared.c`, `lint_rules.c`, `lint.c`, `lint.h` | `MSL163` warning on `Shared[Scalar]` | `tests/commands/check/lint-shared-scalar` |
| `tests/lsp/aliases`, `tests/commands/search/no-args` | new module listed | recorded |

## Alternatives considered

- **Biased counts (shipped in PR #8894, replaced here).** Faster on synthetic 100M single-threaded clone+drop loops (6.6 ns vs 21.5 ns), but caused spurious deep copies on cross-thread move-then-`edit()`/`take()`, deferred drops until the creator isolate drained mail, doubled the header size (32B vs 16B), and coupled `shared.c` to isolate tokens and mail. Because Manuscript borrows by default, clones happen at ownership boundaries where predictability and exact cross-thread uniqueness matter far more than 15 ns.
- **Unbounded `Shared[T]` allowing `Closeable` resources.** Silently skipped `Closeable.close()`, broke single-owner resource guarantees, and allowed direct `Pipe` cycles.
- **Pure-stdlib `.get()`-only access.** Forced `.get()` at every read site and prevented passing `Shared[T]` to `&T` functions.
- **Separate `Rc`/`Arc` types; `Weak[T]` (fights copy-on-write).**
