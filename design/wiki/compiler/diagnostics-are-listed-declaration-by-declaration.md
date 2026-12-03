# Diagnostics are listed declaration by declaration

`order_diagnostics` follows C's `check/order.c`: what lies outside every body
(imports, signatures, constants) comes first, by position; then each function or
test body's findings, declaration by declaration, in the order the checker found
them; a fallthrough (reported at the function's name) is last in its declaration.
`check_project` passes the body ranges. The checker therefore reports in C's walk
order inside a body: an assignment target (`x = v` on an immutable `x`) before its
value. A function returning `Never` is checked for fallthrough like any other, and
a `match` on a type with no cases still gets its arms walked for their flow, with
their findings dropped.
