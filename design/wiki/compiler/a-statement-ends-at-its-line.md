# A statement ends at its line

After each statement of a block, `Parser.end_statement` requires the end of the line, a `}`, or a block's closing brace before it; anything else is "expected end of statement, found X" with C's advice for the token (`end_hint` in `parse_diag.ms`: no `def`, `lambda`, `elif`, `new`, inline conditional, `?` misuse, commas, `{`, otherwise "put one statement per line"). `->` gets its own message. `void` is parsed as a statement of its own here, so a statement right after it is allowed. Not yet: the `&` message, and statements inside match arms.
