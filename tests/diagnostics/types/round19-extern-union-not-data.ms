// conform: tags=types,stdlib,tier-core
// conform: phase=check
import (
	CInt from "@std/c.ms",
	stringify from "@std/data/json.ms",
)

extern union RawU {
	a CInt
	b Float32
}

fn main() Void {
	u := RawU(a: 7)
	s := stringify(u)
	print(s)
}
