# `?` and discarded results are checked in the body

`?` is checked where it is written (`check_try_enclosing`): the function must
return a Result (every Result fails with `Error`, so there is no error type to compare). Inside a lambda the
result is not known yet, so nothing is reported there (`in_lambda`).

A call statement is checked when it is written (`check_discarded`): `x()?` must
leave Void, and a bare call returning a Result is rejected unless a `void`
before it drops it on purpose (`after_void`; the parser makes `void` its own
statement). Only call shapes are checked: an `if` or `match` statement takes the
type of its branches in ms1, which is not a dropped value.

The last statement of a block that is not a function body is not checked: it may be the value of an `if` or `match` (`value_tail`, `body_block`).
