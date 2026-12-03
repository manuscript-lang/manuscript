# A call reports the type arguments it leaves unbound

`infer_generic_fn_call` reports MS3080 for any type parameter that neither the arguments, the expected result nor a default fixes, not only for calls with a lambda waiting on it. The message is C's: `write make[T, Int](...)` shows what the call fixed as its type and the unbound parameter as its name, with `argument`/`arguments` agreeing in number.

It stays silent when an argument already failed (a diagnostic, an error type, or an unfixed case), when a callback has the wrong arity, when the expected type is in error, and inside a function whose own result type is unknown, so one mistake is not reported twice.
