[Wiki](../index.md) › [Compiler](index.md)

# The self-hosted ownership checker follows aliases, scopes and last uses

Verified: `tools/ms1/own/src/check.ms` walks lowered HIR twice. Pass 0 records each local's last-use clock and loop ends; pass 1 reports. A bare-name binding, a record with a `&` field and a `&` result alias the local they look at (`root`), so moving or changing the owner while the binding is read later is reported. HIR carries only what the walk needs (`param_modes`, `ret_borrow`, `field_borrows`, `cloned_nodes`); a struct `.clone()` returns its operand node, so `cloned_nodes` is the only trace of it. Unhandled HIR tags are ignored, so a new construct is invisible until the walk handles it.

Apply when: adding an ownership diagnostic to the self-hosted checker, or chasing a false error it reports on compiler packages.
Evidence: `tools/ms1/own/src/check.ms`, `tools/ms1/own/src/own_test.ms`, fixtures in `tests/diagnostics/ownership/`.
Verify: `ms check --only types compiler/<pkg>/ms.toml` stays clean for hir, mir, opt, own, syntax, emit, emit_cl and link, and the failing `--phase check` list does not grow.
