[Wiki](../index.md) › [Compiler and build](index.md)

# There are no function-size tiers in the emitter

Verified: size-based `optnone`/`optsize` tiers (`"ms-huge"`, module-wide `-O0` fallback, held-value re-emit in `backend.c`) are deleted; huge functions compile at normal optimization levels and `[embed]` emits per-file functions/data.

If a generated function becomes slow in LLVM, diagnose with `opt -time-passes` / `llc -time-passes` and split straight-line runs in MIR rather than reintroducing a size switch.
Apply when: diagnosing slow Release codegen on large functions or generated data.
Verify: large generated functions build cleanly without `-O0` fallback or frame overflow.
