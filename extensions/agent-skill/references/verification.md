# Verification

Formal proofs live beside ordinary Manuscript code and are stripped from compiled executables (zero runtime cost). They lower from Manuscript's 30-op MIR to Lean 4.

## Commands and setup

```sh
ms check --only verify file.ms           # check rules + prove all obligations in Lean 4
ms check --only verify ms.toml --in sub  # filter obligations to files matching "sub"
ms build file.ms --emit lean -o Verify.lean  # emit Lean 4 module + verifyReport (no Lean needed)
```

To run proofs locally, install `elan` and the toolchain pinned in `lean/lean-toolchain` (`leanprover/lean4:v4.37.1`):

```sh
curl -sSf https://raw.githubusercontent.com/leanprover/elan/master/elan-init.sh | sh -s -- -y --default-toolchain none
export PATH="$HOME/.elan/bin:$PATH"
elan toolchain install leanprover/lean4:v4.37.1
```

## Primitives (`@std/test/verify.ms`)

Import `given`, `require`, and `prove` from `@std/test/verify.ms`:

- `given[T]()` introduces an arbitrary symbolic value of type `T` (valid only inside `verify` blocks; `T` must be a data type without `Closeable` resources or opaque handles, `MSV006`).
- `require(cond)` assumes a precondition. Inside a regular function it must appear at the top of the body before other statements (`MSV002`); verified callers prove it statically and unverified callers check it at runtime.
- `prove(cond)` asserts a property on every reachable path for all symbolic inputs that satisfy preceding `require(...)` calls (valid only inside `verify` blocks, `MSV001`).

## Type laws (`invariant()` and `transition(next)`)

Declare `fn T.invariant() Bool` and `fn T.transition(next T) Bool` alongside `type T`:

- Every constructor returning `T`, `T?`, or `T!` must establish `invariant()`.
- Every `fn var T.*` method must preserve `invariant()` and satisfy `transition(next)` whenever its `require(...)` preconditions hold.
- External code cannot mutate a law-bearing type's fields directly (`MSV005`) or construct an `invariant()` type outside constructors, its own methods, or `verify` blocks (`MSV010`).
- `invariant()`, `transition(next)`, and `verify` blocks must be pure (`MSV004`) and use exact signatures (`MSV003`).

## Complete verified example

Covers `invariant()`, `transition(next)`, mutating loops (`fn var` + `List` + `Set`), early-exit search, and `verify` blocks:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, prove, require from "@std/test/verify.ms"

type MonotonicCounter {
    count Int
    max Int
}

fn MonotonicCounter.invariant() Bool {
    return self.max >= 0 and self.max <= 1000000 and self.count >= 0 and self.count <= self.max
}

fn MonotonicCounter.transition(next MonotonicCounter) Bool {
    return next.max == self.max and next.count >= self.count
}

fn new_counter(max Int) MonotonicCounter? {
    if max < 0 or max > 1000000 {
        return null
    }
    return MonotonicCounter(count: 0, max: max)
}

fn var MonotonicCounter.add_steps(n Int) Void {
    require(n >= 0 and n <= self.max - self.count)
    for _i in 0..n {
        self.count = self.count + 1
    }
}

fn copy_list(xs List[Int]) List[Int] {
    var out List[Int] = []
    for x in xs {
        out.append(x)
    }
    return out
}

fn contains_value(xs List[Int], target Int) Bool {
    for x in xs {
        if x == target {
            return true
        }
    }
    return false
}

verify "counter, list copy, and early-exit search" {
    max := given[Int]()
    n := given[Int]()
    require(max >= 0 and max <= 1000000)
    require(n >= 0 and n <= max)
    c := new_counter(max)
    if c != null {
        var cur = c
        cur.add_steps(n)
        prove(cur.count == n)
    }

    xs := given[List[Int]]()
    len := xs.length()
    out := copy_list(xs)
    prove(out.length() == len)

    ys := given[List[Int]]()
    target := given[Int]()
    has := ys.contains(target)
    prove(contains_value(ys, target) == has)
}
```

## What proves automatically

- **Scalars and safety:** checked integer arithmetic (overflow, div-by-zero, narrowing to `UInt8`/`Int32`/etc.), bitwise ops (`&`, `|`, `^`, shifts, `rotl`/`rotr`, `clz`/`ctz`/`popcnt`, `~`), records, nested records, `Option`, `Result`, and enums.
- **Symbolic collections:** `List[T]`, `Bytes`, `String`, `Set[K]`, and `Map[K, V]` (`length`, `is_empty`, `contains`, `get`, `add`, `remove`, indexing, and `for x in xs` loops building `List`/`Set`).
- **Unbounded loops:** counted `for i in 0..n`, `for i in a..b`, `while i < n`, `while i <= n`, `while i > 0`, stepped, multi-accumulator, nested, early-exit (`return` inside loop), and slot-mutating loops (`List.append`, `Set.add`, `Map.add`, `self.field` updates) discharged by closed-form induction without unrolling.
- **Closures and closed-world interfaces:** captured environments, devirtualized calls, and module-scoped `interface` dispatch over all concrete implementors.

## Common failures and fixes

| Symptom / Code | Fix |
| --- | --- |
| `MSV001` (`given`/`prove` outside `verify`) | Move `given[T]()` and `prove(...)` inside a top-level `verify "name" { ... }` block. |
| `MSV002` (`require` after statements) | Put all `require(...)` preconditions at the very top of the function body. |
| `MSV004` (impure call in `verify`/law) | Keep `verify`, `invariant()`, and `transition(next)` pure; pass pure data in instead of doing I/O. |
| `MSV005` / `MSV010` (bypassing type laws) | Mutate law-bearing fields inside `fn var T.*` methods and construct `T` in a constructor function returning `T`, `T?`, or `T!`. |
| `MSV008` (overflow or missing bound) | Add tight `require(...)` bounds (for example `n >= 0 and n <= 1000000`) so checked arithmetic cannot overflow `Int`. |
| Non-counted `while` loop or custom theorem | Export with `ms build file.ms --emit lean -o Verify.lean`, inspect `verifyReport` (`Proven` / `Assumed` / `Unverified`), and prove directly in Lean 4 against `Manuscript.Exec` and `Manuscript.Loop.runLoop_ind`. |
