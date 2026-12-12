// conform: tags=diagnostics
// conform: phase=check
result Int! = fail("empty")
    return result
// expect-error: MS1000 3:13-3:14 expected ':=', found '='
