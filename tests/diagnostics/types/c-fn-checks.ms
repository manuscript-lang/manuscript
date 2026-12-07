// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import CInt, c_fn from "@std/c.ms"

fn compare(a, b CInt) CInt { return a - b }

fn takes_text(text String) CInt { return 0 }

fn returns_text(a CInt) String { return "" }

fn takes_float(a Float32) Float32 { return a }

fn main() Void {
	_ok := c_fn(compare)
	_bad_param := c_fn(takes_text)
	_bad_result := c_fn(returns_text)
	_bad_float := c_fn(takes_float)
	base CInt := 3
	_closure := c_fn(fn(a CInt) CInt => a + base)
}
