// conform: tags=faults,tier-stdlib
// conform: phase=run
// conform: origin=the stdlib list checks an index with the same fault as the built-in list
import (
	stdout from "@std/io/io.ms",

	StdList from "@std/internal/runtime/list.ms",
)

fn main() Void {
	var xs = StdList[Int]()
	xs.append(41)
	void stdout().write(f"{xs.at(0) + 1}\n")
	void stdout().write(f"{xs.at(1)}\n")
}
// expect-exit: 134
// expect-stdout: 42
// expect-stderr: index 1 out of range for length 1; use get_or(index, default) to avoid the fault
// expect-stderr:   at std-list-index-fault.ms:14 in main
