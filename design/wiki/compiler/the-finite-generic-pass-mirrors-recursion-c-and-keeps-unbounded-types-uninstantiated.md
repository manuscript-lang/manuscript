[Wiki](../index.md) › [Compiler and build](index.md)

# The finite generic pass reports growing recursion and keeps those types uninstantiated

Verified: `tools/ms1/hir/src/check_finite.ms` ports `src/compiler/check/signatures.c` for declarations: a graph of mentions between user types, enums and interfaces, each mention's arguments as shapes over the owner's parameters, walked from every node that reaches a cycle. A mention of a declaration already being followed must carry that application's arguments, else MS3040 names `Owner.member`. A parameter belongs to its declaration (`param:S0.T`), so `T` of two types never compare equal.

- Reporting is not enough: `instantiate_struct` would still follow `I[List[T]]`, `I[List[List[T]]]`, … until the stack ends (#7815). The declarations on the reported cycle go into `Checker.unbounded_structs` and are left uninstantiated.
- Member positions come from the parser's recorded offsets (fields, case fields) and `Ast.name_span` (interface operations), not from the type node.
- Not yet ported: the generic function half of `signatures.c` (`ms_check_finite_functions`, the "plain" wording).

Apply when: changing generic instantiation, adding a kind of type declaration, or touching MS3040.
Evidence: `tools/ms1/hir/src/check_finite_test.ms`, `tests/diagnostics/types/ms3040-*.ms`.
Verify: `ms1 check --only types tests/diagnostics/types/testrecursivetypespreserveinitializationandhash-12.ms` reports both errors and does not overflow.
