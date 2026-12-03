# Methods with their own type parameters are instantiated at the call

`fn var SeededRandom.shuffle[T](...)` is a method of a plain type with a type parameter of its own. The checker skips its body until a call names the instance: the method-call path in `check_expr.ms` runs `infer_generic_fn_call` with the receiver type, which infers `T` from the arguments and calls `instantiate_method(cx, fid, targs, recv_ty)` (the receiver becomes `self`).

- Before this, the call used the uninstantiated method: its body was never checked, lowered to values with no operands, and `shuffle` looped forever (`tests/lang/stdlib/random-distributions.ms` hung). Regression fixture: `tests/lang/functions/generic-method-own-type-param.ms`.
- A method of a generic type (`ReadStream[T].next`) is already an instance: every type parameter of its declaration is bound in `fn_substs`, so the call leaves it alone. Instantiating it again bound `T` to `Int` and broke `watch` streams.
- `buffered-streams.ms` and `fs-watch-overflow.ms` still hang for another reason (not yet found).
