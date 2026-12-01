// conform: tags=lists,faults,tier-core
// conform: phase=run
fn main() Void {
	var xs = [1, 2, 3]
	xs.truncate(-1)
}
// expect-exit: 134
// expect-stderr: List.truncate: length must be 0 or more, found -1
// expect-stderr:   at truncate-negative-fault.ms:5 in main
