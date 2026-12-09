# An import-removal edit follows the statement's tokens

`hir/src/import_fix.ms` ports `src/compiler/check/imports.c`: it lexes the module, drops line-break tokens, and deletes a redundant binding with its neighbouring comma, keeps the comments between them, or takes the whole line or statement when nothing else is on it. `from` is an identifier token read by its text (the lexer has no keyword token for it). The old byte-scanning builder in `resolve_diag.ms` is gone. A clause is a separate import declaration in the AST, so the statement is found from the tokens, not from the declaration span.
