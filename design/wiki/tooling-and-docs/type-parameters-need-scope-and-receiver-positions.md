[Wiki](../index.md) › [tooling-and-docs](index.md)

# Type parameters need scope and receiver positions

Verified: hover, definition, references and rename ignored type parameters, because the checker records a parameter as a type variable with no symbol. The checker now stamps each type variable with the module and offset of the parameter that declares it (`ms_check_param_variable`), and every written type records its name offset (`MsTypeRefRecord`), so a use finds its parameter by that site, not by re-resolving scopes.

Rules that cost time:
- Identities are `MsIdentity` structs compared with `ms_identity_equal`, never formatted strings; names compare as text so two checked programs agree.
- Records restored from the module cache carry no offset or name; both index users check with `recover`, which skips the cache.
- Methods of one type merge into one impl block that keeps only the first receiver, so each `Method` keeps its own `receiver_args`.
- A receiver argument names the type's parameter and must match it (`fn Box[U].get` is an error), so it is a use of the type's parameter, not a new declaration.
- The checker appends a variable's bounds on every receiver resolution; dedupe them for display.
- `main` is found by name; refuse renaming it, since no graph edge names it.

Evidence: index, tests.
