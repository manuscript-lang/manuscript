// conform: tags=diagnostics,formatter,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/expression_conveniences_test.go:18 TestExpressionConvenienceRejections
fn f() String => return "a" + 1
// expect-error: MS3001 4:29 operator operands require the same type, found String + Int
