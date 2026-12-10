// conform: tags=generics,numbers,tier-core
// conform: phase=run
// conform: origin=a variable bounded by a type set calls the operations its members share
import stdout from "@std/io/io.ms"

type Whole = Int | Int8 | UInt16

fn halfway[T Whole](low, high &T) Float {
	return (low.to_float() + high.to_float()) / 2.0
}

fn main() Void {
	var small Int8 = -4
	var wide UInt16 = 9
	void stdout().write(f"{halfway(2, 5)} {halfway(small, 2)} {halfway(wide, 10)}\n")
}
