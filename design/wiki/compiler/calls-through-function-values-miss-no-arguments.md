# Calls through function values leave out no argument

A function type names no parameters, so a call through one (`callback()`,
`factory(x)()`, a record field) reports each missing argument by position:
`missing argument 1: Int in call to callback; pass it positionally, without a
label` (`emit_indirect_call`). The callee name is left out when the callee is not
a plain name.

A local made from a function literal that gives a parameter a default may leave
that argument out (`lenient_calls`, from `Ast.lambda_has_default`, which reads the
defaults the parser now keeps in the literal's extra data). Defaults of a literal
are not yet filled in by the lowerer.
