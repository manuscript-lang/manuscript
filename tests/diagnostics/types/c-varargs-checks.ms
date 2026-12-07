// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi

import CChar, CInt, ConstPtr from "@std/c.ms"

extern fn c_printf(fmt ConstPtr[CChar], ...) CInt from "printf"

fn narrow(fmt ConstPtr[CChar]) Void {
	small Int16 := 3
	flag Bool := true
	single Float32 := 1.5
	text := "no"
	void c_printf(fmt, small)
	void c_printf(fmt, flag)
	void c_printf(fmt, single)
	void c_printf(fmt, text)
}

fn missing() Void {
	void c_printf()
}
