[Wiki](../index.md) › [Testing and conformance](index.md)

# The resource matrix generates every operation, call form and argument form

Verified: `make resource-matrix` (`tools/resource-matrix.mn`, run in `nightly-safety.yml` on `main`) generates each `(operation × direct or method-value call × temporary or named argument)` and runs accepted cases in Debug and Release against the `made-N` / `closed-N` oracle.

- Passthrough and discard behavior come from declarations (`src/stdlib/*.mn`, `src/compiler/natives/`), never hardcoded name lists, and native discard rules apply only to native collection methods (#3106).
- `resource-matrix` also checks `mn search prelude.<Type> --json` for `List`, `Map`, `Set`, and `Result`, failing when an operation mentioning a type parameter outside a callback has neither a row in `operations()` nor a reason in `exempt()`.

Apply when: adding or changing a standard operation that takes, returns, or discards a `T`, or a call form.
Evidence: [tools/resource-matrix.mn](../../../tools/resource-matrix.mn).
Verify: add a row to `operations()` and run `make resource-matrix`.
