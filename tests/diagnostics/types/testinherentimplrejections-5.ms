// conform: tags=diagnostics,formatter,interfaces,records,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/inherent_methods_test.go:36 TestInherentImplRejections
type B {
	x Int
}

fn B.m[U](u &U) &U {
	return u
}
// expect-error: MS3000 9:5 returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`
