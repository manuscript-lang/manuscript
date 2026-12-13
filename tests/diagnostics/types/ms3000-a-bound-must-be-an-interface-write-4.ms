// conform: tags=diagnostics
// conform: phase=check
fn same[T, E Error](first &T!, second &T!) Void => return

fn first() Void => same(first: f(), second: other())
// expect-error: MS3000 3:14 a bound must be an interface; write [T SomeInterface], where SomeInterface is declared with 'interface'
// expect-error: MS2001 5:32 unknown binding f
// expect-error: MS2001 5:45 unknown binding other; run 'ms search other' to look up stdlib or project symbols
