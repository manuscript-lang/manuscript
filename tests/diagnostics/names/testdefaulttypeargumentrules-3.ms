// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/default_type_arguments_test.go:25 TestDefaultTypeArgumentRules
fn f[A = B, B = Int](value &B) B => value
// expect-error: MS2001 4:10 unknown type B
