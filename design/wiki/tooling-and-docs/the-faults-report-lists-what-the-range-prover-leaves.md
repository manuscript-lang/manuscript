[Wiki](../index.md) › [Tooling and docs](index.md)

# `ms build --emit faults` lists the fault sites the range prover leaves

Verified: after `mir_optimize`, each remaining `*.chk`, `list.get` or `MT_FAULT` is a fault the prover could not discharge; none left means the function cannot fault, modulo the compiler and natives. Reachability is from `main`, so a driver must call what you study. Constant nonzero divisors are skipped (the back end folds them). Plan and stages: [fault-freedom-report](../../proposals/fault-freedom-report.md). Mutation fixtures: `tests/commands/build/emit-faults-*`.

Apply when: changing `opt_range*.c`, adding stdlib code whose faults matter, or extending verification.
