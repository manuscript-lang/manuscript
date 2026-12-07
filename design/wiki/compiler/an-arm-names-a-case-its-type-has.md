# An arm names a case its type has

An arm over a nullable that writes a literal, or a capitalised name that is not `null` or `some` (`Some(v)`, `None`), is MS2001 "a literal pattern cannot match nullable" or "unknown case X of nullable; cases: null, some" (with a close name suggested). Such an arm reads no names in its body, and the match's exhaustiveness is not reported after it, as C walks it for types only.

A lone lowercase name in an arm over an enum is "'other' is not a case of S; a lone lowercase name binds a nullable's payload...": only a nullable binds a payload with a bare name. A name starting with `_` stays a catch-all binding.
