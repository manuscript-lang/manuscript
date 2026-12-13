// conform: tags=diagnostics
// conform: phase=check
type Holder[T] {
	r T!
}

fn first() Holder[Int] => Holder(f())
// expect-error: MS2001 7:34 unknown binding f
