// conform: tags=faults,lists,tier-core
// conform: phase=run
// A counter below the list's length reads in range; the same counter on a shorter list,
// and on a list the loop shrinks, still faults with the index error.
fn total(xs &List[Int]) Int {
	var t = 0
	for i in 0..xs.length() {
		t += xs[i]
	}
	return t
}

fn longer(xs, ys &List[Int]) Int {
	var t = 0
	for i in 0..xs.length() {
		t += ys[i]
	}
	return t
}

fn main() Int {
	print(total([1, 2, 3]))
	print(longer([1, 2], [3, 4, 5]))
	print(longer([1, 2, 3], [4, 5]))
	return 0
}
