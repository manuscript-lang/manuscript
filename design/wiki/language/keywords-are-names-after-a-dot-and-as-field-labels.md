[Wiki](../index.md) › [Language](index.md)

# Keywords are names after a dot and as field labels

Decision (Chinmay, #3511): reserve a keyword only where it means something. The lexer (`ms_tok_is_contextual`, `src/compiler/syntax/token.c:81-103`) turns `break continue enum export extern fixture for if import in interface match return test type while` into names after `.` and as a `word:` label starting a line or following `(` or `,` (and parameter/field names before a type in `parse_type.c:345`). `else`, `fn`, `?`, `var`, `self`, `void`, `true`, `false`, `and`, `or`, and `not` stay reserved everywhere.

Why: `command[T]` binds flags to same-named fields, so `--continue` needed a field named `continue`.

Failure mode: a parameter named like a contextual keyword lexes as a name, but cannot be read as a value (`{for}` fails) because bindings keep the full reserved set. Add a word to the contextual set only if no statement or expression can start with `word:`.

Apply when: changing the keyword list, labels, or field syntax.
Evidence: `src/compiler/syntax/token.c:81-103`, `src/compiler/syntax/lex_token.c:15`, `src/compiler/syntax/parse_type.c:345`.
Verify: `c.continue` and `continue Int` parse; `{for}` fails cleanly.
