# Match arms share one value type

The first arm with a value fixes the type of a `match` used as a value; a later arm
of another kind (text, number, Bool, Float) reports `expected T, found U` at its
value (`arms_disagree`). Arms that convert (nullable, Result, integer widths,
interfaces) are left to the conversion.

A function argument for a callback parameter (a function type naming the callee's
type parameters) with another parameter count reports `callback mismatch: the
function takes 1 parameter but this position expects 0`, then binds nothing
(`report_callback_arity`, in `infer_generic_fn_call`).
