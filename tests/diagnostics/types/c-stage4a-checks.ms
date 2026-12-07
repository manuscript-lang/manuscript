// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi

import CErrno, CInt, Ptr from "@std/c.ms"

extern fn bad_void() CErrno[Void]

extern fn bad_ptr() CErrno[Ptr[CInt]]

extern fn bad_str() CErrno[String]

extern fn bad_sym() CInt from "msrt_panic"

extern union EmptyU { }

extern union NumU {
	a CInt
	b UInt32
}

fn check_unions() Void {
	_x := NumU(a: 1, b: 2)
	_y := NumU(1)
}
