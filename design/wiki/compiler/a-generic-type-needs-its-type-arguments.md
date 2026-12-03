# A generic type needs its type arguments

`resolve_type_node` rejects a generic struct or enum written with too few or too many type arguments, none included: MS3000 "ReadStream requires 1 type arguments, found 0; write ReadStream[T1]", or "Trio takes 2 to 3 type arguments" when trailing parameters have defaults. Aliases use the same code (MS3000), as C does. A name bound as a type parameter in the current substitution is skipped.
