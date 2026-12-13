import borrow, shared from "@std/shared.ms"

fn main() Void {
	n := shared(42)
	s := shared("hello")
	print(borrow(n))
	print(s)
}
