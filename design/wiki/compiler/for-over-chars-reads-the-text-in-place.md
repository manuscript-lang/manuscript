# `for c in text.chars()` reads the text in place

ms1 built a `List[String]` of every scalar for each `text.chars()` loop. The `chars_1M` competence program was 21x C `ms` (700 ms against 33 ms), with 98 instructions per scalar.

`check_for_chars` (`hir/src/check_expr.mn`) recognises the `msrt_string_chars` call that `chars()` builds and desugars the loop to a byte offset: while `offset < text.length()`, take `HK_STR_SCALAR_TEXT(text, offset)`, advance by its length, run the body. The advance happens before the body, so `continue` needs no step. `MOP_STR_SCALAR_TEXT` is inline in LLVM for a byte below 0x80 (an inline string of one byte) and calls `msrt_string_scalar_text` for longer scalars; Cranelift always calls it. `MOP_STR_LEN` and `MOP_STR_IS_EMPTY` are now inline too (they called the runtime). Result: `chars_1M` about 0.1 ms; LLVM folds the constant text.

- Matches C `ms` (`src/compiler/lower/lower_for.c`, `source_chars`). `split` loops still build a list.
- Fixture: `tests/lang/strings/chars-loop-reads-in-place.mn` (multi-byte scalars, empty text, `continue`, `break`, heap and inline text).

Name LLVM locals `name{digit}_{id}`, never `name{digit}{id}`: `%cs4` + op 93 and `%cs` + op 493 both print `%cs493` and LLVM rejects the module. Only the ms1 build shows it; CI uses C `ms`, so run `tests/lang/strings/string-chars-loop.mn` with ms1.
