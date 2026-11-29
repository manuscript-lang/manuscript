[Wiki](../index.md) › [Language](index.md)

# No special `get` accessor declarations

Decision: the owner rejected `get name -> Type` accessor syntax merged in #516 (2026-10-16) and asked for ordinary members: observational reads such as `length` are methods called as `items.length()`. Do not reintroduce a second member category or accessor-specific dispatch without a new decision; `List` and `Bytes` `length()` lower directly without a runtime call.

Apply when: proposing property-like syntax, a read-only member kind, or migrating methods to properties.
Evidence: native member lowering in `src/compiler/lower/`.
Verify: `get` is an ordinary identifier everywhere; a `List.length()` call involves no runtime function call.
