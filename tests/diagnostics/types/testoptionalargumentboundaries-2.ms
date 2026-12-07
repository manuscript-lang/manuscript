// conform: tags=diagnostics,formatter,numbers,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:25 TestNullableArgumentBoundaries
fn f(value Float?) Void => return

fn call() Void => f(4)
// expect-error: MS3001 6:21 expected Float?, found Int (in argument 'value' of f)
