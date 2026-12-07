[Wiki](../index.md) › [Compiler and build](index.md)

# `bench --ops` counts follow each compiler's MIR shape

Verified: `ms bench --ops` counts the instructions of the MIR it is given. C `ms` counts SSA MIR (after `mir_elaborate`: block parameters, no local slots). ms1 keeps locals as `load`/`store` slots and leaves promotion to LLVM, so the same loop counts about 3x more (`for i in 0..100 { t += i }`: C 544, ms1 1566). Both are stable across platforms and backends, which is all the documentation promises; numbers are not comparable between the two compilers.

Do not add a special factor or rewrite the counter to match. Counts match only if ms1 grows an SSA promotion pass in `compiler/opt`; re-record any `--ops` gate after that change.

Apply when: comparing `--ops` output of `ms` and `ms1`, or adding a MIR promotion pass.
