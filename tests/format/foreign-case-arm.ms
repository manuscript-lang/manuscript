// conform: tags=diagnostics,parser,tier-core
// conform: phase=parse
// conform: origin=foreign-syntax diagnostics
enum E {
    A
}

fn f(e &E) Int {
    match e {
        case A: return 1
    }
}
// expect-error: MS1000 10:14-10:15 expected '=>', found name 'A'
// expect-format-exit: 1
