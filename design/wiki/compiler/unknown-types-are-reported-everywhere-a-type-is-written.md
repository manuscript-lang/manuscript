# Unknown types are reported wherever a type is written

C reports an unknown type in every written type. ms1 reports it for:

- the error type of `T!E` (`check_type_node_unknowns` descends into both halves);
- generic function signatures: the function's own type parameters are known names while the signature is checked (`check_signature_unknowns`), so only a real unknown is reported;
- lambda parameter and result annotations.

## Calls through an unknown name with type arguments

`name[T](..)` where `name` is not bound reports the unknown binding (with the
import or declare hint) before the type arguments are checked, the same as a
plain `name(..)` call. Prelude type names such as `List` and `Map` are bound, so
they are never reported here.

## A bare case that two enums share

A bare name (`X`) that is a case of more than one enum in scope reports
`ambiguous alternative case X; qualify it with its type`, even with a type
annotation (`report_ambiguous_case`). Top-level constants without a written type
are not yet checked this way.

## Bytes needs its import

`Bytes` is declared in `@std/bytes.mn` like any other standard type, so a module
that writes it without importing it gets `unknown type Bytes; add: import Bytes
from "@std/bytes.mn"`. It is no longer in the always-known list of
`is_known_type_name`.

`Bytes(x)` takes a list of bytes or Ints (MS3001 otherwise, with a `.to_bytes()`
hint for a String); further arguments, and any positional argument to the native
`List`, `Map` and `Set` constructors (only `reserve:` is named), report `too many
positional arguments`.
