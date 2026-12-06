// conform: tags=testing,tier-core
// conform: phase=check
import Ptr, null_ptr from "@std/c.ms"

extern fn calloc(count, size UInt64) Ptr[Int32]

export fn main() Int {
	numbers := calloc(1, 4)
	read := numbers.read
	make := null_ptr[Int32]
	numbers.write(1)
	return 0
}
// expect-error: MS3000 9:21 `read` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure
// expect-error: MS3000 10:13 `null_ptr` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure
