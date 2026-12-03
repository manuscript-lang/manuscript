// conform: tags=functions,closures,tier-core
// conform: phase=run
import panic from "@std/core.ms"

fn add(a Int, b Int = 5) Int {
	return a + b
}

fn main() Void {
	alias := add
	if alias(1) != 6 { panic("the default of an inferred copy was lost") }
	if alias(1, 10) != 11 { panic("a supplied argument was lost") }
}
