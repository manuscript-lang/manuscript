// conform: tags=numbers,tier-core
// conform: phase=run
import (
	panic from "@std/core.ms",
	infinity, nan from "@std/math/math.ms",
)

fn main() Void {
	if not (infinity > 1.0e300) { panic("infinity is not above every finite Float") }
	if not (-infinity < -1.0e300) { panic(
		"negative infinity is not below every finite Float"
	) }
	if nan == nan { panic("nan equals itself") }
	if infinity != infinity { panic("infinity differs from itself") }
}
