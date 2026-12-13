// conform: tags=diagnostics
// conform: phase=check
enum Wrapped[T] {
	value(r T!)
}

fn first() Wrapped[Int] => Wrapped.value(f())
// expect-error: MS2001 7:42 unknown binding f
