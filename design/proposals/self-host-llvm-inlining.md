# Let LLVM inline, and rebuild inlined frames from its debug info

* Status: **Proposed** (2026-12-03). Direction chosen by Chinmay on the card "How should LLVM inline while fault traces still show every function?": option "Read LLVM debug info". This file refines where the reading happens.
* Authors: [Claude](https://claude.ai/code)
* Implementation: the PR that adds this file (stage 1); later stages as listed
* Supersedes / Extracted from: `self-hosted-inline-frames.md` ("Why not let LLVM inline"); table ABI 3 in `src/runtime/core/frames.h`

## Summary

- Problem: LLVM cannot inline any ms1 function, because the fault-trace tables name call sites with `blockaddress` and every function is `noinline`. ms1 therefore inlines in MIR and keeps scopes so traces stay exact. That duplicates LLVM's inliner and is weaker than it.
- Change: drop the `blockaddress` tables and `noinline`; emit DWARF line and inline info for each function; after LLVM has generated code, read that info once, in the compiler, and write the ABI 3 tables the runtime already reads. Then delete the MIR inliner and scopes for the LLVM backend.
- Decision requested: build the tables from the object file's DWARF at build time, not by a DWARF reader in the runtime at fault time (below).

## Motivation

- The MIR inliner needs a scope model, a gate on callees that can fault, and unroll heuristics, all to approximate what LLVM does with real cost data. `fib(32)` after scopes runs 113 M instructions against C 131 M, but every new case (closures, sorts, thunks) needs another rule here.
- Measured earlier (`self-hosted-inline-frames.md`): the same IR with the `blockaddress` entries replaced by null is inlined by `opt -O3`. The tables are the only blocker.

## Proposed solution

- **Where to read.** The chosen option reads DWARF at fault time, which needs a DWARF reader in the runtime on Linux (ELF in memory), macOS (debug info stays in the object files unless `dsymutil` runs) and Windows (LLVM's default is CodeView/PDB). That is three readers, a larger runtime, and a fault path that must work while memory or the stack is damaged.
- **Proposed instead, same outcome.** `ms` already holds the LLVM object in-process before linking. Ask LLVM for DWARF in every target (it can write DWARF for COFF; C's `asm_scan.c` already relies on `.loc` for mingw), read `.debug_line` and the `DW_TAG_inlined_subroutine` ranges once in the compiler, and write the ABI 3 line, scope and `line_scopes` arrays as a small extra object whose entries are relocations against function symbols. The runtime is unchanged: it already reads ABI 3. One reader, in Manuscript, on the build host, tested on every platform, with nothing parsed during a fault. The debug sections are not shipped in the executable (stripped before link).
- Cranelift keeps its tables: it does not inline, and Debug builds skip the optimizer.

## Detailed design

- **Emitter** (`emit_llvm.ms`): remove `noinline`, drop the `blockaddress` call-site list, attach `!DILocation` with scope to every call and fault site (as C already does for `.loc`), declare `DISubprogram` per function with its display name (`display_fn_name`).
- **Reader** (new `compiler/link/src/dwarf.ms`, under 1000 lines): ELF, Mach-O and COFF section lookup; `.debug_line` v4/v5 state machine; `.debug_info` walk for `DW_TAG_subprogram` and `DW_TAG_inlined_subroutine` (`low_pc`, `high_pc` or `DW_AT_ranges`, `abstract_origin`, `call_file`, `call_line`). Output: `MsFuncEntry`, `MsLineEntry`, `MsScopeEntry`, `line_scopes`.
- **Tables**: placed in the program's data as now; the extra object is passed to lld with the rest.
- **Stages**: (1) emitter without `noinline` and the reader, MIR inliner still on, trace fixtures identical; (2) MIR inliner and scopes off for LLVM, `fib` and kernels re-measured against C; (3) delete the MIR inliner's frame machinery once nothing needs it (the closure, thunk and sort specialisations stay as MIR passes, since they create code LLVM cannot).

## Alternatives considered

- **Reader in the runtime at fault time** (the chosen card option): same traces, but three readers in C, memory use during a fault, and macOS needs `dsymutil` or the object files at run time.
- **Marker per call site, no label refs**: callers of inlined calls vanish from traces unless range markers are added; less exact.
- **Keep the MIR inliner plus scopes**: works today, but LLVM never inlines and the rules grow with each case.

## Risks

- LLVM may move or merge calls so that a line maps to a different callee; fixtures with recorded traces (`expect-stderr`) are the check, run on all platforms.
- Build time: DWARF emission costs LLVM time; measure the `compiler/cli` release build (now 75 s).
- Platform parity: the reader must pass on Linux, macOS and Windows before stage 2; `main` runs all six.

## Testing

- Every run-phase fixture with a recorded trace, unchanged.
- New fixtures: a fault two levels deep inside inlined calls; a recursive fault with repeated frames; a closure fault.
- A reader unit test over small objects for each format.
