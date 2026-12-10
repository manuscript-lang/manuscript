// conform: tags=diagnostics,formatter,interfaces,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/interface_hints_test.go:97 TestInterfaceHintDoesNotRecommendInvalidImplementationReceivers
interface A {
	fn a() Int
}

interface B {
	fn b() Int
}

fn f(value &A) B => value
// expect-error: MS3001 12:21 expected B, found A (in the return value); use a concrete value implementing B
