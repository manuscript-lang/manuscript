// conform: tags=diagnostics,try-result,tier-core
// conform: phase=check
// `Result` is never written: a result is built with bare `ok` and `error`, called or
// not, with or without type arguments or labels.
fn main() Void {
	a := Result[Int].ok(1)
	b Int! := Result.ok(3)
	c := Result[Int].error(Error("x"))
	d := Result[Int].ok(value: 4)
	k := Result[Int].ok
	e := Result[Int, Error].ok(1)
	print(1)
}
// expect-error: MS2001 6:22 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
// expect-error: MS2001 7:22 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
// expect-error: MS2001 8:22 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
// expect-error: MS2001 9:22 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
// expect-error: MS2001 10:22 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
// expect-error: MS2001 11:29 Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)
