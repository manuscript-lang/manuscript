// conform: tags=types,tier-core
// conform: phase=check
// Regression tests for `c_fn` rejecting `var`-parameter functions, `extern fn`, generic
// functions, and bodiless intrinsics, and `for` rejecting unbounded generic `T`.
import (
	CFn, c_fn from "@std/c.ms",
	panic from "@std/core.ms",
)

fn mut_cb(var x &Int32) Void {
	x = 1
}

extern fn ext_cb(x Int32) Int32

fn gen_cb[T](x T) T {
	return x
}

fn bad_cfn_targets() Void {
	a := c_fn(mut_cb)
	void a

	b := c_fn(ext_cb)
	void b

	g CFn[fn(Int32) Int32] := c_fn(gen_cb)
	void g

	p := c_fn(panic)
	void p
}

fn bad_for_unbounded[T](x &T) Int {
	var count = 0

	for item in x {
		void item
		count += 1
	}

	return count
}
