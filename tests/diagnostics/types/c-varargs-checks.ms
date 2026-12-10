// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi

import CInt, ConstPtr from "@std/c.ms"

extern fn printf(fmt ConstPtr[UInt8], ...) CInt

fn not_c_values(fmt &ConstPtr[UInt8]) Void {
	flag Bool := true
	text := "no"
	void printf(fmt, flag)
	void printf(fmt, text)
}

fn missing() Void {
	void printf()
}
