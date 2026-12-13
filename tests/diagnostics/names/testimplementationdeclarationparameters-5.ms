// conform: tags=control-flow,diagnostics,formatter,generics,interfaces,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/compiler_test.go:546 TestImplementationDeclarationParameters
interface Read[V] {
	fn get() V
}

type Box[T] {
	value T
}

fn Box[U].get() U {
	return self.value
}
// expect-error: MS2001 12:17 unknown type U
// expect-error: MS2001 12:8 unknown type U
