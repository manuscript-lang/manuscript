# An error leaves the rest of a statement to be read

C goes on reading what an error leaves, and reports only what is new:

- `for x in values { ... }` with `values` unknown still reads the body, with `x` of unknown type.
- `owner().value = replacement()` reads the written place first (`owner`), then reports "assignment requires a type field", then reads the value. A base that is not a place is read as a value, so its own names are checked.
- Arithmetic with one operand already in error judges neither operand (`name + "x"` with `name` unknown reports only the unknown name).
