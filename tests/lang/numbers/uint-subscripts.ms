// conform: tags=numbers,lists,tier-core
// conform: phase=run
// conform: origin=a UInt position reads and writes a list element and a byte
import stdout from "@std/io/io.ms"

fn main() Void {
	var xs = [10, 20, 30]
	var at UInt = 1
	var count UInt = 3
	xs[at] = 99
	xs[at] += 1

	var total = 0
	for i in 0..count {
		total += xs[i]
	}

	bytes := "hey".to_bytes()
	void stdout().write(f"{xs} {total} {bytes[at]}\n")
}
