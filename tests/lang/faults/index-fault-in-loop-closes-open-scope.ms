// conform: tags=faults,scope-cleanup,lists,tier-io
// conform: phase=run
// conform: origin=emit llvm: a checked list access that faults leaves through the same exit as a posted fault, closing what is open
import stdout from "@std/io/io.ms"

type Marker {
	name String
}

fn move Marker.close() Void! {
	void stdout().write(f"closed {self.name}\n")
}

fn total(xs &List[Int], upto Int) Int {
	marker := Marker("sum")
	var t = 0
	var i = 0

	while i < upto {
		t += xs[i]
		i += 1
	}

	void stdout().write(f"{marker.name} {t}\n")
	return t
}

fn main() Void {
	void stdout().write("start\n")
	void total([1, 2, 3], 3)
	void total([1, 2, 3], 5)
}
// expect-exit: 134
// expect-stdout: start
// expect-stdout: sum 6
// expect-stdout: closed sum
// expect-stdout: closed sum
// expect-stderr: index 3 out of range for length 3; use get_or(index, default) to avoid the fault
// expect-stderr:   at index-fault-in-loop-closes-open-scope.ms:20 in total
// expect-stderr:   at index-fault-in-loop-closes-open-scope.ms:31 in main
