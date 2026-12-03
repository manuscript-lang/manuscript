# Standard-library constants resolve like any other constant

`check_expr.ms` turned the names `infinity` and `nan` into float literals before looking at the imported constants, and the literal text (`0x7FF0000000000000`) was read as a decimal, so `infinity > 0.0` was false and `exp2(-infinity)` returned `Infinity`. Both names are ordinary exported constants of `@std/math/math.ms` (`1.0 / 0.0`, `0.0 / 0.0`); the const-expression path evaluates them correctly, so the name check is gone. A rule that matches an identifier by spelling is a bug waiting for the next module that uses the name.

Fixture: `tests/lang/numbers/stdlib-infinity-and-nan-constants.ms`.
