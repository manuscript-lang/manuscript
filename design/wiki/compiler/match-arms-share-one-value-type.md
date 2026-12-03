# Match arms share one value type

The first arm with a value fixes the type of a `match` used as a value; a later arm
of another kind (text, number, Bool, Float) reports `expected T, found U` at its
value (`arms_disagree`). Arms that convert (Optional, Result, integer widths,
interfaces) are left to the conversion.
