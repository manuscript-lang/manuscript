// conform: tags=diagnostics,generics,alternatives,tier-core
// conform: phase=check
// A type that heads a case takes no more type arguments than it declares, in a call, a
// bare case and a `match` arm.
enum Slot[T] {
	Full(value T)
	Empty
}

fn main() Void {
	a := Slot[Int, String].Full(1)
	b := Slot[Int, String].Empty
	c := Result[Int, Error].ok(1)
	d := Slot[Int].Full(2)
	match d {
		Slot[Int, String].Full(value) => print(value)
		_ => print("empty")
	}
}
// expect-error: MS3000 11:10 Slot takes 1 type argument, found 2; remove the extra ones
// expect-error: MS3000 12:10 Slot takes 1 type argument, found 2; remove the extra ones
// expect-error: MS3000 13:10 Result takes 1 type argument, found 2; remove the extra ones
// expect-error: MS3000 16:9 Slot takes 1 type argument, found 2; remove the extra ones
