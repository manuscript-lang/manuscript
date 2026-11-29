[Wiki](../index.md) › [Language](index.md)

# Default arguments must not leak across callable replacement

Decision: ordinary `type` fields may have default expressions. Constructors evaluate supplied arguments before omitted defaults in field order (earlier fields available to later defaults); explicit values skip defaults. Source function defaults evaluate in the callee's scope.

- Interface operation `T? = null` defaults need both interface and operation type parameters in scope.
- Lowering must distinguish a substituted `T?` payload from an omitted optional-parameter layer, and keep `ok_or` call-site positions accurate via its checked omission metadata.
- Replacing a defaulted function through a mutable binding with a non-defaulted function must reject omission.

Apply when: changing callable metadata, assignment, generic inference, default arguments, or function-value tooling.
Evidence: [canonical default rules](../../../documentation/core-language/functions/declarations-and-calls.md#default-arguments), [native default behavior](../../../tests/lang/faults/default-arguments.ms), [generic Optional callback regressions](../../../tests/lang/closures/generic-optional-callbacks.ms).
Verify: replacing a defaulted function variable with a required-argument function rejects omitted arguments.
