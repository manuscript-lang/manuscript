[Wiki](../index.md) › [Standard-library design](index.md)

# Options `type`s as plain defaults; fetch helpers are methods

Decision: a function taking a settings `type` declares `options FetchOptions = FetchOptions()` (not `FetchOptions? = null`) so callers write `fetch(url, FetchOptions(method: HttpMethod.Post))`.

- A function takes at most three parameters; a fourth moves optional settings into `<Thing>Options` passed last with defaulted fields (bounds use `max_bytes`, `max_entries`, `max_depth`, `timeout`; modes are enums).
- Absent values use `T?` (`null`) rather than parallel boolean flags (`Url.query` is `String?`), ordered after required fields.

Apply when: adding options `type`s, constructors, or functions with >3 parameters.
Evidence: [fetch.mn](../../../src/stdlib/net/fetch.mn), [fetch fixture](../../../tests/lang/stdlib/fetch.mn).
Verify: `mn test tests/lang/stdlib/fetch.mn`, `make repo-check` (`tools/stdlib-rules.mn`).
