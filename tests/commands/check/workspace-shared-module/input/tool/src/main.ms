import (
	farewell from "@greeter/lib.ms",
	greeting from "@greeter/lib.ms",
)

fn main() Void {
	print(greeting("tool"))
	print(farewell("tool", 2))
}
