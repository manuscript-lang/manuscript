// conform: tags=closures,diagnostics,generics,lists,tier-core,try-result
// conform: phase=check
// An unknown type in a generic signature and in a lambda annotation is reported where it is
// written and nowhere else; an unrelated mistake after it is still reported.
fn collect[T](items &List[T], step fn(&T) Missing!) Missing! {
	return step(items[0])
}

fn first() Void {
	result := collect(items: [1, 2], step: fn(value Int) Missing! => error(Error("none")))
	unrelated Int := "wrong"
}
// expect-error: MS2001 5:43 unknown type Missing; declare it with 'type Missing { ... }' / 'enum Missing { ... }' / 'interface Missing { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 5:53 unknown type Missing; declare it with 'type Missing { ... }' / 'enum Missing { ... }' / 'interface Missing { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 10:58 unknown type Missing; declare it with 'type Missing { ... }' / 'enum Missing { ... }' / 'interface Missing { ... }', declare it as a type parameter, or import it
// expect-error: MS3001 11:22 expected Int, found String (in the initializer of 'unrelated')
