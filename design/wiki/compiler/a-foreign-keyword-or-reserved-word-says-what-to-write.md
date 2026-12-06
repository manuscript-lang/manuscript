# A foreign keyword or reserved word says what to write

- A lone name written as a statement that is another language's keyword (`throw`, `const`, `async`, `elif`, `yield`, ...) reports that keyword's advice instead of "only a call ... can be a standalone expression statement" (`foreign_keyword_advice` in `parse_diag.mn`, the table of C's `parse_stmt.c`). `pass` and `let` keep their own fixes.
- A `type`, `enum`, `interface` or import name must be a plain name: a keyword or symbol there reports "expected a name, found X" with the reserved-word hint (`Parser.expect_name`), not a silent unnamed declaration.
- `test` is followed by text in double quotes; `fixture` and `bench` keep their own forms.
- An operator-and-`=` token (`+=`) is named by its operator (`'+'`) in an "expected X, found Y" message, one character wide, as C does.
- `type`, `test` and `fixture` where an expression belongs say they are reserved words (`expression_hint`); a `self` parameter reports "expected a name, found 'self'" with the receiver advice.
- A case payload takes no defaults (`parse_param_group(..., defaults: false)`); an assignment whose left side is not a name, member or index is reported at its first token.
