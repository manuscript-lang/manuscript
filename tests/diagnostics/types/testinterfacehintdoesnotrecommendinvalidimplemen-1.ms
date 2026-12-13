// conform: tags=diagnostics,formatter,interfaces,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/interface_hints_test.go:96 TestInterfaceHintDoesNotRecommendInvalidImplementationReceivers
interface Shape {
	fn area() Int
}

fn f() Shape => 1
// expect-error: MS3001 8:17 expected Shape, found Int (in the return value); Int does not satisfy Shape (area is missing)
