// Guard: a search loop called through a wrapper function or `any` unrolls like the same
// loop called directly. Needs ReleaseFast (see tools/perf-counts.ms): checked builds
// keep a different loop shape.
fn direct(xs &List[Int], t Int) Bool {
	for x in xs {
		if x == t { return true }
	}
	return false
}

fn wrapped(xs &List[Int], t Int) Bool {
	return direct(xs, t)
}

fn through_any(xs &List[Int], t Int) Bool {
	return xs.any(x => x == t)
}

fn main() Void {
	var xs List[Int] = []
	for i in 0..64 { xs.append(i) }

	var hits = 0

	for r in 0..200000 {
		if direct(xs, 64 + r % 3) { hits += 1 }
		if wrapped(xs, 64 + r % 3) { hits += 1 }
		if through_any(xs, 64 + r % 3) { hits += 1 }
	}

	print(f"{hits}")
}
