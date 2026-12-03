[Wiki](../index.md) › [Compiler](index.md)

# Ownership and drops read one flow graph per function

Decision (Chinmay, 2026-12-03, approving `self-host-drops.md` revision 3): `compiler/flow` builds one control-flow graph per HIR function. Blocks hold events on places (a local, or a field path of one): define, read, move, mutate and scope end. `facts.ms` computes the move state of every place at each block entry (uninit, live, moved, maybe moved) and which locals are read afterwards. Ownership diagnostics and drop placement read these facts; neither walks HIR again, and neither matches local names or text.

Verified (2026-12-03): `build` has a rule for every HIR tag in 1,099 programs of `tests/lang` and `tests/diagnostics/accepted`; any tag without a rule lands in `Flow.unhandled` instead of being skipped, so a new construct cannot be invisible.

Apply when: adding an ownership diagnostic or a drop, or a new HIR tag with operands (give it a rule in `flow.ms`, with its operand uses).
Evidence: `compiler/flow/src/{flow,facts,places}.ms`, `design/proposals/self-host-drops.md`.
Verify: `compiler/flow/src/flow_test.ms` (`ms test compiler/flow/ms.toml`); a sweep that builds the graph for every function of the conformance programs reports no unhandled tags.
