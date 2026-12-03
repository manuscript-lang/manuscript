# Bytes print as `Bytes(1, 255)`

`emit_to_string` (`check_methods.ms`) had no case for `Bytes`, so `f"{bytes}"` and every `expect_equal` message on bytes came out empty (and a failing `expect_equal` of a `List[Bytes]` crashed the test runner before it printed anything). `Bytes` now share the list expansion with the prefix `Bytes(` and the suffix `)`. Fixture: `tests/lang/strings/bytes-to-string.ms`.

- `Bytes.split` calls `msrt_bytes_split` (it was an empty extern body that answered an empty list). A builtin method taken as a value (`f := data.split`) still reaches that empty body: `try_bound_method` needs to wrap the builtin in a closure, as for any builtin method (`bytes-split.ms` last test).
- The list expansion is about 70 lines of hand-built HIR; a runtime formatter call would be smaller and faster to compile.
