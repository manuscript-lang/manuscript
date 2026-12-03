# Parse errors recover per statement and per chunk

ms1 reports many parse errors in one run, so an agent fixes them in one pass instead of one round trip each. The parser has a panic state: the first error after a resync is reported and later ones are dropped until the parser resyncs.

- **Statement resync.** A block (and a `match` arm list) skips a failed statement to the next newline outside brackets, or to the `}` that closes the block, and goes on. A block that recovered a statement marks the statements around it, so the same mistake is not reported again by the enclosing expression.
- **Declaration resync.** A failed declaration is skipped to the next column-0 line that starts a declaration, or to any column-0 line once the brackets opened since the declaration began are closed. This is C's chunk rule (`partial_lines.c`), not a guess.
- **Lexer.** A lexical error becomes one invalid token and skips the rest of its line, one error per line. The brackets in the skipped part still open and close as tokens. A declaration keyword at column 0 inside open brackets cuts them off; the lexer reports them at the end of the file. The parser stays quiet at an invalid token.
- **What a chunk reports** (`Parser.reported_diags`) follows C: all its errors when each one sits in an indented line below the chunk's first line (C can drop that statement and retry), otherwise only the first, which is its first lexical error. A file with no column-0 line reports one error. Parse errors inside a statement a lexical error drops are not reported.

C reports one error where more would help (a broken chunk with an error at a column-0 line). Matching it keeps the conformance diff at zero for those fixtures; reporting more there is a change for both compilers.

**Specific messages.** C names the habit a mistake comes from (a label written with `=`, `x++`, a tuple, a slice, a guard, a bare value as a statement). ms1 keeps the same wording and span; the message constants are in `parse_diag.ms`. A bare value is rejected unless the statement sits in a value block (a match arm or an `if` expression), as `Parser.value_ok` tracks; the operand of `void` is its own statement after the marker, so it may be any expression. Equality and ordering are one comparison level, as in C, so they do not chain.

An interface member that is not an operation, an operation with a body, an empty interface (a lone `...` marker is allowed), a method inside a type, and a closure written with `fn` but no types (or with types but no `fn`) each have C's message. The extern-fn body check is made by the declaration loop, not by `parse_fn`, because interface operations share `parse_fn`.
