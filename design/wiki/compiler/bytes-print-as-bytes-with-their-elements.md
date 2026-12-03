# Bytes print as `Bytes(1, 255)`

`emit_to_string` (`check_methods.ms`) had no case for `Bytes`, so `f"{bytes}"` and every `expect_equal` message on bytes came out empty (and a failing `expect_equal` of a `List[Bytes]` crashed the test runner before it printed anything). `Bytes` now share the list expansion with the prefix `Bytes(` and the suffix `)`. Fixture: `tests/lang/strings/bytes-to-string.ms`.

- `Bytes.split` is still unimplemented in ms1 (it answers an empty list), so `tests/lang/stdlib/bytes-split.ms` fails with a readable message now.
- The list expansion is about 70 lines of hand-built HIR; a runtime formatter call would be smaller and faster to compile.
