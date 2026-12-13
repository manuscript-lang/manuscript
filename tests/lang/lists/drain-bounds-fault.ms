// conform: tags=lists,faults,tier-core
// conform: phase=run
fn main() Void {
	var xs = [1, 2, 3]
	xs.drain(2, 5)
}
// expect-exit: 134
// expect-stderr: List.drain: start/end must satisfy 0 <= start <= end <= 3; found start 2 and end 5
// expect-stderr:   at @std/collections/collections.ms:<LINE> in List.drain
// expect-stderr:   at drain-bounds-fault.ms:5 in main
