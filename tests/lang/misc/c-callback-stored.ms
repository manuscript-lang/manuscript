// conform: tags=testing,tier-stdlib
// conform: phase=run
// ms: allow_effect ffi

// C keeps the callback `signal` was given and calls it later, during `raise`: a
// different extern call, on the same runtime thread.
import CFn, CInt, Ptr, c_fn from "@std/c.ms"

extern fn c_signal(signal CInt, handler CFn[fn(CInt) Void]) Ptr[Void]? from "signal"

extern fn c_raise(signal CInt) CInt from "raise"

fn handle(signal CInt) Void {
	print(f"handled {signal}")
}

fn main() Void {
	floating_point CInt := 8
	void c_signal(floating_point, c_fn(handle))
	void c_raise(floating_point)
	print("done")
}
// expect-exit: 0
// expect-stdout: handled 8
// expect-stdout: done
