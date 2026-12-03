# An index is an Int, and a failed call's written types are still looked up

Reading a list or Bytes with an index of another type reports `expected Int, found String` (`checked_index`, `check_expr.ms`).

A call to an unknown name reports the name only, as C does, but a function literal among its arguments still has the types it writes looked up, so an unknown parameter type gets its import hint (`check_lambda_type_unknowns`). A lambda parameter whose written type does not exist is not also reported as uninferrable. An unknown binding's near-name candidates are values only (locals, constants, functions, `print`, `ok_or`), never types.
