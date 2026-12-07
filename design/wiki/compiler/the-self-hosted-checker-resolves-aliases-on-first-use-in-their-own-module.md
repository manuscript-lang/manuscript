[Wiki](../index.md) › [Compiler and build](index.md)

# The self-hosted checker resolves type aliases on first use, in their own module

Verified: an alias is another name for its target, so `tools/ms1/hir/src/check_alias.ms` keeps an entry per alias (not a type) and `resolve_alias_use` in `check_expr.ms` resolves it where it is written. The target resolves in the alias's module (`Checker.enter_module`), with only the alias's parameters as type variables, so declaration order and an importing module's names do not matter. A non-generic alias is cached; one that reaches itself reports MS2002 once, where it is declared.

- A new module-level name table goes into `NameScope` / `enter_module` / `leave_module`, not into another copy of the struct and enum saving code.
- The parser must give an alias its parameters (`add_type_params`), and `is_known_type_name` in `resolve_diag.ms` must know the name, or a use reports "unknown type".
- Not yet: type sets (`type N = Int | Float`) and the type of a generic alias in `ms1 search`.

Apply when: changing type-name resolution or adding another kind of type declaration.
Evidence: `tools/ms1/hir/src/check_alias_test.ms`, `tests/diagnostics/names/diag-alias-cycle.ms`, `tests/lang/aliasing/type-alias.ms`.
Verify: `ms1 check --only types tests/lang/aliasing/type-alias.ms` passes.
