// conform: tags=faults,lists,tier-core
// conform: phase=run
// A counter below the list's length when the loop starts does not make a read in range
// once the loop body has emptied the list: the read still faults.
fn shrinking(var xs &List[Int]) Int {
	var t = 0

	for i in 0..xs.length() {
		xs.clear()
		t += xs[i]
	}

	return t
}

fn main() Int {
	var xs = [1, 2, 3]
	print(shrinking(xs))
	return 0
}
