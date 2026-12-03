# A function type shows its `var` parameters

`type_show` prints `fn(var List[Int]) Int` as C does; the type already carries which parameters are `var`. A plain function with both a `var` parameter and a parameter default is rejected as a value (MS3000, same text as C), because the value's thunk cannot fill the default and pass the changed argument. A call through a local whose type failed to check is silent (the binding was already reported) but its arguments are still checked.
