// conform: tags=closures,mutation,diagnostics,tier-core
// conform: phase=check
// A closure kept in a binding borrows what it captures until the binding is last used:
// the captured list cannot change, and a captured Int cannot be reassigned, while the
// closure is still called.
fn count_after_append() UInt {
	var xs = [1, 2, 3]
	size := () => xs.length()
	xs.append(4)
	return size()
}

fn read_after_assign() Int {
	var n = 1
	read := () => n
	n = 5
	return read()
}

export fn main() Int {
	return (count_after_append().to_int() or 0) + read_after_assign()
}
// expect-error: MS3000 9:5 cannot change `xs` while `size` captures it (closure, at 8:5); finish using `size` before this, or reorder so the change comes after its last use
// expect-error: MS3000 16:5 cannot reassign `n` while `read` captures it (closure, at 15:5); finish using `read` before this, or reorder so the change comes after its last use
