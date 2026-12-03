# A binding in an inner block may not reuse an outer name

`x :=`, `var x` and a `for` variable written in a deeper block than a visible `x` give MS3000
"binding x shadows an outer binding" (`Checker.check_shadow`). Depth is the number of open
blocks (`local_depths`, kept beside `local_sites`); parameters count as the function body's
own level, a loop variable as one deeper than its loop. `cx.locals` is flat and keeps a closed
block's names, so a candidate counts only if it is a parameter or sits in an open block.
Names starting `_` and `self`, and library sources, are exempt. Not covered yet: lambda
parameters and captures, narrowing and match payload bindings.
