# A declaration may not reuse a name

`report_declared_name` (`check_project.mn`) checks each top-level declaration of a user module: a prelude constructor name (`some`, `null`, `ok`, `error`) is "reuses a prelude constructor name", an intrinsic or prelude type name keeps its reports, and a name the module already declared is "duplicate or intrinsic name". C also reports the constructor reuse together with the prelude-name reuse when both apply.

A call of a payload case whose name two enums share (`Ready(value: 1)`) is "ambiguous alternative case Ready", as the bare name already was.
