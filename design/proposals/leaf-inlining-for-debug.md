# Leaf inlining for Debug builds

* Status: **Implemented** (2026-12-09, checked against `6f110a04`; skeptical review: Revise, both blocking findings addressed: a unit test that fails when the pass stops copying, and the wiki, `opt/README.md`, `opt.h` and `--opt` help now say Debug inlines leaves)
* Authors: Claude, for [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR (`src/compiler/opt/opt_leafinline.c`)
* Extracted from: [list-in-stdlib.md](list-in-stdlib.md) (stage 2, the Debug gate)
* Direction: "Small leaf-only MIR inliner" (owner, decision card, 2026-12-09). It narrows "no inlining in Cranelift
  Debug" from [replace-custom-inlining-with-llvm.md](replace-custom-inlining-with-llvm.md) (owner, 2026-12-08).

## Summary

- Problem: Cranelift inlines nothing, so a collection written in Manuscript pays a call per `length()` and `at(i)` in Debug.
- Change: one MIR pass copies small leaf bodies into callers, only when the back end does not inline.
- Decision requested: none (owner chose this option).

## Motivation

Measured with `valgrind --tool=callgrind`, Debug, `MS_CACHE=off`, 2M appends then 10 passes summing every element:

```manuscript
var total UInt = 0
var j UInt = 0
while j < xs.length() {
	total += xs.at(j)
	j += 1
}
```

| List | Instructions |
| --- | --- |
| built-in `List[UInt]` (`xs[j]`) | 217.5M |
| `StdList[UInt]`, no inlining | 1,213.3M (5.6x) |
| `StdList[UInt]`, this pass | 433.5M (2.0x) |

- Without the pass, moving `List` to the standard library makes every Debug program slower by a call per element read.
- Non-goals: Release (LLVM inlines), closures, interface calls, recursion, loops, anything the removed
  `opt_inline*.c` did beyond one leaf copy. The remaining 2.0x is load forwarding and the bounds proof, not calls.

## Detailed design

**What is a leaf** (`is_leaf`): a function with a body in this module that

- has no `call`, `call.ind`, `call.method` or `slot` instruction (runtime calls are allowed),
- has no branch to its own or an earlier block (no loop),
- is not `MINL_NEVER`, not a closure body (`closure.cap` reads its own frame's environment), and not
  `keeps_scoped` (the verifier lets a scoped closure be kept only across a call boundary),
- has at most `LEAF_MAX_INSTS` = 24 instructions.

**The pass** (`opt_leafinline`, an early step after `opt_sortgen`):

- Leaves are decided once, before any copy. A leaf has no call, so copying never makes a new site and one walk is
  the whole pass: no call graph, no cycles, no budget, no fixpoint.
- A call to a leaf is replaced by its blocks: the caller's block is split at the call, parameters become block
  parameters of the copied entry, each `ret` becomes a branch to the rest with the result as its parameter
  (`MM_BORROW` when the callee has `ret_borrowed`, else `MM_MOVE`).
- It runs after elaboration, so the copied body already holds its own drops and unwind exits; no ownership rule changes.
- `MOP_DepthEnter` is not copied (a leaf cannot recurse).

**Fault traces**: the copy gets a `MirScope` (callee name and file, parent = the call's scope, `call_line` = the
call's line) and the callee's own scopes are re-parented under it, so a fault still prints the callee as a frame.
A body with no source location (glue, close thunks) gets no scope; its instructions take the call's location.
Verified: `tests/lang/faults/fault-trace-through-inlined-calls.ms` and a three-frame trace are byte-identical
with the pass on and off.

**Limits a user can see**: a leaf whose every call was copied may vanish from a Debug binary, so a debugger cannot
break in it, and its locals are not named inside the copy (`names` are not copied). A leaf in another Debug unit is
an import with no body here and stays a call; generic methods are instantiated in the calling unit, so `List`
methods are covered. `ms test` and `ms bench` build one unit and inline across modules.

**When it runs**: only when `MirModule.inline_leaves` is set, which `ms_backend_passes` sets when the back end is
Cranelift. `ms build --emit mir --opt` has no back end and prints MIR without it. The Debug unit cache already
keys on the build type; the pass reads no environment.

**The size limit is measured, not guessed.** Debug instructions, seven programs, limit swept over 0 (off), 8, 16, 24, 48, none:

| Program | off | 16 | 24 | 48 | none |
| --- | --- | --- | --- | --- | --- |
| `StdList` loop above | 1,213.3M | 433.4M | 433.5M | 439.4M | 439.5M |
| `suite/dispatch` | 5,340.4M | 4,700.4M | 4,580.4M | 4,580.4M | 4,580.4M |
| `suite/exprparse` | 10,810.6M | 10,473.7M | 10,473.7M | 10,473.7M | 10,473.7M |
| `suite/objgraph` | 1,573.6M | 1,566.8M | 1,566.9M | 1,566.8M | 1,566.9M |
| `suite/strings` | 1,995.9M | 1,990.4M | 1,990.6M | 1,990.5M | 1,990.4M |
| `suite/sim` | 5,128.7M | 5,128.7M | 5,128.7M | 5,128.6M | 5,128.7M |
| `suite/interp` | 4,808.6M | 4,910.7M | 4,910.7M | 4,910.7M | 4,910.7M |

- 24 is the smallest tested value that keeps the `dispatch` gain (16 is 2.6% slower); nothing tested above it is
  faster anywhere. 8 inlines `length()` but not `at()`: 953.5M on the list loop. Values between the grid points were not run.
- Compiler work for a Debug build of `tools/repo-check.ms` (callgrind on `ms`): off 3,182M, 24 3,269M (+2.7%),
  none 3,341M (+5.0%). Binary size +0.3% at 24.
- `interp` is 2.1% slower with any limit. Its MIR differs only by two inlined `print` wrappers outside the hot
  loop; the extra instructions are register moves in `run` (frame 0xd0 to 0xe0). This is register allocation
  shifting or block layout (copied blocks are appended), not added work. The cause was not isolated further; it is
  the known cost of this pass.
- Skipping call sites in `cold` blocks was tried: compile cost +2.4% instead of +2.7%, but the list loop went to
  473.5M. Not kept.
- Six `tests/checks/ownership-counts` programs allocate less in Debug with the pass (for example `field_via_clone`
  42 to 22 allocations, 0 live blocks at exit): a clone across a former call is now seen and removed by the copy
  passes. Their `expect-debug` lines are lowered; they now fail if the pass stops firing.
- Release, for the record (pass forced on, not shipped): `objgraph` -9.5%, `dispatch` +0.8%, three others within 0.2%.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/opt_leafinline.c` | new pass, 164 lines | `tests/unit/opt_leafinline_unit.c` (copies, scopes, non-leaves stay calls); `conform` (5,929 fixtures, Debug); closure and `keeps_scoped` callees are covered by `lang/closures/sort-with-capturing-comparator`, `lang/closures/resource-result-holds-moved-callback` |
| `src/compiler/opt/opt_pipeline.c`, `opt_internal.h` | one early step | `MS_OPT_VERIFY=1` verifies the module after the step |
| `tests/checks/ownership-counts` | six lower `expect-debug` counts | `make count-check` |
| `src/compiler/mir/mir.h`, `src/driver/backend.c` | `inline_leaves`, set for Cranelift | `tests/commands/build/emit-counted-append-unchecked` (MIR dump unchanged) |

## Alternatives considered

- **Do nothing**: Debug stays 5.6x on list reads once `List` is stdlib code; the owner rejected "accept slower Debug".
- **Restore `opt_inline*.c`** (2,538 lines): call graph, cycles, closures, interfaces, budgets. Removed two days ago for its bugs; a leaf copy needs none of it.
- **Intrinsic-only**: keep `length` and `at` as compiler-known operations. That is the special case the List move removes.
- **Run it in Release too**: one pipeline for every build type, but it duplicates LLVM and moved `dispatch` by +0.8%.
- **No size limit**: same speed as 24 on all seven programs, 2.3% more compile work.

## Open questions

- Run it in Release as well? Evidence for: Debug now makes fewer allocations than Release on six count programs, and
  `objgraph` was 9.5% faster with it forced on. Against: `dispatch` +0.8%, and the owner chose LLVM for Release
  inlining on 2026-12-08. Recommendation: keep Release unchanged here; measure `make perf-counts` with it on as a
  separate change.
