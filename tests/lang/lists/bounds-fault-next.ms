// conform: tags=lists,faults,perf,tier-core
// conform: phase=run
// conform: origin=range pass: relational bounds proofs
import stdout from "@std/io/io.ms"

fn next_sum(a &List[Int]) Int {
	var t = 0
	for i in 0..a.length() {
		t += a[i + 1]
	}
	return t
}

fn main() Void {
	void stdout().write(f"{next_sum([1, 2, 3])}\n")
}
// expect-exit: 134
// expect-stderr: index 3 out of range for length 3; use get_or(index, default) to avoid the fault
// expect-stderr:   at bounds-fault-next.ms:9 in next_sum
// expect-stderr:   at bounds-fault-next.ms:15 in main
