// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import c_align, c_memory, c_size, c_str from "@std/c.ms"

fn main() Void {
	_a := c_size[String]()
	_b := c_align[String]()
	_c := c_memory[String](2)
	if cs := c_str("hi") {
		_p := cs.pointer()
	}
}
