# compiler/verify

Formal verification layer (`verify.h`):

- Enforces structural, purity, and law-encapsulation rules (`MSV001`–`MSV010`) for `verify "name" { ... }`
  blocks, `fn T.invariant() Bool`, `fn T.transition(next T) Bool`, and `@std/test/verify.ms`
  (`given`, `require`, `prove`).
- Exports lowered 30-op MIR modules directly to Lean 4 (`Manuscript` library in `lean/`) with exact
  operational semantics, runtime contract trust classification (`Proven` / `Assumed` / `Unverified`),
  loop-induction obligations, and `verify`/law proof obligations.
- Optionally invokes `lake env lean` as an isolated child process via `base/process.h` to check generated
  theorems and map any failure back to Manuscript source locations.
