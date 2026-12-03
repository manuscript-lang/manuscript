# An expression body is ordered as a body

The parser spans a body written `=> value` by its arrow, not by the value. `order_diagnostics` places a diagnostic inside a body by the body's span, so errors in an expression body were ordered with the signatures, by position. The bodies list now runs an expression body to the end of its declaration, so a signature's errors come first and the body's after, as in C.
