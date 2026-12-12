// conform: tags=control-flow,diagnostics,formatter,generics,interfaces,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/compiler_test.go:547 TestImplementationDeclarationParameters
interface Read[V] {
	fn get() V
}

type Box[T] {
	value T
}

fn Box[Int].get() T {
	return self.value
}
// expect-error: MS2001 12:19 unknown type T; declare it with 'type T { ... }' / 'enum T { ... }' / 'interface T { ... }', declare it as a type parameter, or import it
