import (
	parse, stringify from "@std/data/json.ms",

	Approved, Mode, approve, safe from "./gate.ms",
)

fn wrap[T](v &T) String {
	return stringify(v).get_or("")
}

export fn main() UInt {
	return wrap(approve("u")).length()
}
