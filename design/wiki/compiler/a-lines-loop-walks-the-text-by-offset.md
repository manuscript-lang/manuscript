# `chars()`, `split` and `lines()` loops walk the text by offset

`for line in text.lines()` built a list of line views first. `lower_for_split` (also the `split` walk, #7916) now takes a `lines` flag: each step calls `msrt_string_line_at(text, at, out, next)`, which writes the line (a view; `\n` or `\r\n` ends it, a lone `\r` stays, a final empty line is not yielded) and, through the pointer, the byte where the next line starts. The step reads that offset back from a local; the loop runs while `at < len`.

- One scan per line: a first version had a second runtime call for the next offset and was 15% slower than the list; with one call, 35 MB and 1.2M lines run in 0.061 s against 0.069 s for the list and 0.065 s for C.
- The op is `MOP_STR_LINE_AT` (a = text, b = extra [at, next address]); both backends emit it, the optimizer treats it as it does `MOP_STR_SPLIT_AT`.
- Fixture: `tests/lang/strings/for-over-lines-visits-lines-without-a-list.ms` (empty text, `\r\n`, no final terminator, a lone `\r`, non-ASCII, pieces kept past the loop, `continue` and `break`; each walk is compared with the list of the same call).

- `chars()` joins the same walk: `LowerFn.chars_receiver` finds a call to `msrt_string_chars` as the loop source, the piece is `MOP_STR_SCALAR_TEXT` and the cursor moves by its width. `check_for_chars` in the HIR checker is gone. Speed is unchanged (0.050 s over 17M scalars). Fixture: `tests/lang/strings/for-over-chars-visits-scalars-without-a-list.ms`.
- Design and review: `design/proposals/self-host-for-sources.md`.
