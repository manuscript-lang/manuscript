# An error leaves the rest of a statement to be read

C goes on reading what an error leaves, and reports only what is new:

- `for x in values { ... }` with `values` unknown still reads the body, with `x` of unknown type.
- `owner().value = replacement()` reads the written place first (`owner`), then reports "assignment requires a type field", then reads the value. A base that is not a place is read as a value, so its own names are checked.
- Arithmetic with one operand already in error judges neither operand (`name + "x"` with `name` unknown reports only the unknown name).

- A binding whose written type is unknown (`xs Vec[Int] := []`) is of unknown type, not of its initializer's type, so `xs.length()` adds nothing.
- The import an unknown type suggests goes at the top of the module, or below a leading comment block set apart by a blank line (`import_point` in `resolve_diag.mn`).
- A line never continues onto the next after a trailing `and` or `or`; "expected an expression, found end of line" names what is missing (`expression_hint` in `parse_diag.mn`).
- A parse error inside an `f"..."` interpolation is reported at its place in the text, the end of the interpolation reading as "end of line", with the column of its `{` and the escape advice.
