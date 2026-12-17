// conform: tags=ownership,strings,tier-core
// conform: phase=run
// Returning a native view (`&Bytes`) of a `hold` parameter and taking a bound method
// value (`s.view_bytes`) both preserve the receiver lifetime without ICE or dangling.
import Bytes from "@std/bytes.ms"

fn first_view(hold s &String) &Bytes {
	return s.view_bytes()
}

fn check_return_view() Void {
	s := "hello".repeat(20)
	v := first_view(s)
	print(v[0])
	print(v.length())
}

fn check_bound_method_view() Void {
	s := "hi".repeat(20)
	f := s.view_bytes
	print(f().decode_utf8() or "bad")
}

fn main() Void {
	check_return_view()
	check_bound_method_view()
}
// expect-exit: 0
// expect-stdout: 104
// expect-stdout: 100
// expect-stdout: hihihihihihihihihihihihihihihihihihihihi
