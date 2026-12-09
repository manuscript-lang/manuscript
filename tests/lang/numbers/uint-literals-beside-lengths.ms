// conform: tags=numbers,types,tier-core
// conform: phase=run
// conform: origin=UInt lengths: literals beside a length, and a nullable list of UInt lists written as a literal
import stdout from "@std/io/io.ms"

fn pick(n UInt?) UInt {
	return n or 0
}

fn main() Void {
	xs List[UInt] := [4, 5, 6]
	rows List[List[UInt]]? := [[1, 2], [3]]
	grown := 1 + xs.length()
	scaled := 2 * xs.length() + 1
	void stdout().write(f"{grown} {scaled} {pick(7)} {(rows or []).length()}\n")
}
