// conform: tags=testing,tier-stdlib
// conform: phase=check
import abs_int from "@std/math/math.ms"

export fn main() Int {
	return abs_int(-3)
}
// expect-error: MS2002 3:8-3:15 module does not export abs_int
// expect-error: MS2001 6:12 unknown binding abs_int
