// conform: tags=diagnostics
// conform: phase=check
fn f() Void => if true: return
// expect-error: MS1000 3:23-3:24 expected '{', found ':'; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'
