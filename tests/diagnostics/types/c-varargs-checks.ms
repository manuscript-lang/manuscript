// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi

import CInt, ConstPtr from "@std/c.ms"

extern fn printf(fmt ConstPtr[UInt8], ...) CInt

fn narrow(fmt ConstPtr[UInt8]) Void {
	small Int16 := 3
	flag Bool := true
	single Float32 := 1.5
	text := "no"
	void printf(fmt, small)
	void printf(fmt, flag)
	void printf(fmt, single)
	void printf(fmt, text)
}

fn missing() Void {
	void printf()
}
