// conform: tags=testing,tier-core
// conform: phase=check
import Ptr, pointer_to from "@std/c.ms"

extern fn calloc(count, size UInt64) Ptr[Int32]?

export fn main() Int {
	numbers := calloc(1, 4)

	if numbers != null {
		read := numbers.read
		make := pointer_to[Int32]
		void numbers.read()
	}

	return 0
}
// expect-error: MS3000 11:25 `read` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure
// expect-error: MS3000 12:17 `pointer_to` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure
