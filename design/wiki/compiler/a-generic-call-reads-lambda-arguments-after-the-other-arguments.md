# A generic call reads lambda arguments after the other arguments

`infer_generic_fn_call` binds type parameters from non-lambda arguments, then from the expected result, then from each lambda in order (`bind_from_lambda`). A lambda is checked with the callee's parameter type under the bindings so far; an unbound parameter stays an error type. Reading lambdas first (as arguments with default `Int` parameters) bound the wrong types by luck.

- A lambda parameter with no context is `MS3080` at the parameter's name. The parser appends each short-lambda parameter's start offset after the `var` flags; `check_lambda` reads it.
- A context whose parameter is already an error type is not reported again; `has_error_ty` covers function types so it does not cascade.
- An optional function context (`(fn(T) U)?`) types the lambda from the function inside; an expression-bodied lambda checks its body against the expected result.
- A `Never` initializer fits any declared type.

Open: explicit type arguments on a method value (`recv.generic[Int]`), receivers like `fn Box[fn(Int) T].apply`, and `MS3080` "cannot infer type arguments" for a call whose lambdas bind nothing.
