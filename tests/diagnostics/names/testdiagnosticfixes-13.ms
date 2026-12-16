// conform: tags=diagnostics,formatter,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/diagnostic_fixes_test.go:33 TestDiagnosticFixes
type Int {
	x Int
}

fn f() Int {
	t := Int(x: 2)
	return 0
}
// expect-error: MS2001 4:1 duplicate or intrinsic name Int; this name is already declared, imported, or built in, so rename one of them
// expect-error: MS3000 9:10 Int is a built-in type with no constructor; write a literal or call a conversion function
