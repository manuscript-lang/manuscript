// conform: tags=stdlib-json,tier-io
// conform: phase=run
// conform: origin=json decode runs a field default that reads earlier fields
import (
	print from "@std/core.ms",
	parse from "@std/data/json.ms",
)

type D {
	a Int = 1
	b Int = a + 1
	c String = f"x{b}"
}

fn main() Void! {
	d := parse[D]("{\"a\":5}")?
	print(f"{d.a} {d.b} {d.c}")

	e := parse[D]("{}")?
	print(f"{e.a} {e.b} {e.c}")
}
