// conform: tags=diagnostics
// conform: phase=check
result Int! = fail("empty")
    return result
// expect-error: MS1000 3:13-3:14 an immutable binding uses ':=' after its type: write 'x Type := value'; '=' binds only after 'var'
// expect-fix: 3:13-3:14 ":="
