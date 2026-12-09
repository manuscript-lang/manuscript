// conform: tags=diagnostics,generics,try-result,tier-core
// conform: phase=check
// Type arguments in an expression are written types: the rules for a result apply there too.
fn id[T](move x T) T => x

fn main() Void {
	a := id[Int!String](ok(1))
	print(a.is_ok())
}
// expect-error: MS1000 7:17-7:23 a result's failure is always Error; write Int! and return error(Error("..."))
