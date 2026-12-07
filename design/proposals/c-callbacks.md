# `CFn`: C calls back into Manuscript

* Status: **Proposed** (2026-12-07)
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Supersedes / Extracted from: item 7 and Stage 4 of `c-abi-externs.md`
* Direction: Chinmay, 2026-12-05/06: reuse `extern`; safety lives in Manuscript wrappers; callbacks take a non-capturing top-level function.

## Summary

- Problem: qsort, signal handlers, and OS callbacks need a C function pointer that runs Manuscript code. `c-abi-externs.md` says the guard is a flag set on every `extern fn` entry.
- Change: add `CFn[F]` and `c_fn(f)`. A callback checks one thing on entry: this OS thread is a Manuscript runtime thread. That is correct for stored callbacks and adds nothing to calls that take none.
- Decision requested: approve the thread check in place of the per-call flag.

## Motivation

C often keeps a callback and calls it during a later, unrelated `extern` call (a registered handler, a comparator kept by a sort object). A flag set around calls that take a `CFn` would abort that valid case. A flag set on every `extern` entry adds a thread-local write to every C call, even for programs that never use callbacks.

## Detailed design

- Type: `export extern type CFn[F]` in `@std/c.ms`. `F` is a function type whose parameters and result are C values (numbers, `Bool`, `Ptr`, `ConstPtr`). It is one word, `null` is `0`, and `CFn[F]?` is nullable, as for `Ptr`. It copies freely.
- Creating: `c_fn(f) CFn[F]` needs `ffi`. `f` must name a top-level function, not a closure and not a method. A closure is rejected with: ``c_fn needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument``.
- Calling: `cb(args)` where `cb` is a `CFn[F]` calls through the pointer with the C ABI, like an `extern fn`. A `CFn[F]?` must be checked against `null` first.
- Entry: `c_fn(f)` yields the address of a generated entry function, one per `f`, with the C signature of `F`. It checks the thread, then calls `f`. It is emitted with C classification for its parameters and result (`c_call.ms`), the same rules an `extern` call uses.
- Thread check: on entry the entry function reads the runtime's per-thread scheduler pointer (`ms_thread_sched`). If it is null the thread is foreign to the runtime (a C library thread, or a blocking-pool thread), and the process exits with `MS_EXIT_ABORT` (134) and a message naming the callback. A callback run later by C on the same worker thread passes. The cost is one thread-local load and a branch per callback, and zero per `extern` call.
- Narrow numbers and `Bool`: C leaves the bits above a narrow argument undefined, so the entry takes each such argument as a whole word and rebuilds the value from the low bits C defines (sign- or zero-extended by the type). A `Float32` arrives in the low half of a vector register; the entry reads the whole register and takes those 32 bits, and returns the same way. A test calls each through a `CFn` in both directions.
- Struct by value in a callback signature is rejected for now with a diagnostic and an issue naming the removal condition; scalars and pointers are supported.
- Stack: the entry runs on whatever stack C called it on. Manuscript code reached from it takes the usual stack-depth check.

## Fit with the language

- **Memory model:** no change. A `CFn` is an address, never freed.
- **Agent ergonomics:** the closure error above names the fix.
- **Platforms:** the entry is emitted through the same classifier on all targets; the thread check is a thread-local read on Linux, macOS, and Windows.

## Measured benefit

Measured with callgrind on `qsort` of 20,000 `CInt` values (about 261,000 callbacks) with a Manuscript comparator on the C compiler (Release, LLVM): the guard `msrt_c_callback_enter` costs 4 instructions per callback (one thread-local load plus a branch, 1.04 M of 12.05 M total). The comparator body and entry cost about 17 instructions, and libc's merge sort the rest, so the guard is about 3% of the whole sort for a trivial comparator. An `extern` call gains no instructions: the guard lives only in the callback entry, so the `extern` call cost is unchanged.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/stdlib/c.ms` | `CFn[F]`, `c_fn` | check fixtures |
| checker (C and `compiler/hir`) | type rules, closure rejection, call through `CFn` | `c-abi` fixtures |
| MIR (C and `compiler/mir`) | entry function, call through pointer | `c_call_test.ms` |
| LLVM, Cranelift (C and ms1) | entry emission, indirect C call | `c_abi_run`, Debug and Release |
| runtime | `msrt_cfn_foreign_thread` abort | thread test with `pthread_create` |

## Alternatives considered

- Flag on every `extern` entry (the earlier proposal): costs every C call, wrong for stored callbacks.
- Flag around calls that take a `CFn`: wrong for stored callbacks.
- No check: a callback on a foreign thread touches scheduler state it does not own.

## Stages

1. Checker and `c_fn`/`CFn` types in ms1 and the C compiler; no codegen yet, rejected at lowering with a clear message.
2. Entry function and indirect call in ms1 LLVM and Cranelift; thread check; tests with `qsort` and a stored callback.
3. Same in the C compiler.
