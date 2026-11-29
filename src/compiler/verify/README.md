# compiler/verify

Layer L4v: static verification over checked Manuscript programs (`verify.h`).

Checks structural and purity rules for `verify "name" { ... }` blocks, `fn T.invariant() Bool`,
`fn T.transition(next T) Bool`, and `@std/test/verify.ms` (`given`, `require`, `prove`), then
discharges verification conditions via a child Z3 process (`z3 -smt2`) and decodes concrete
counterexamples back to source names and positions.
