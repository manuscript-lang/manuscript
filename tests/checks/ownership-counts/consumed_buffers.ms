// expect-debug: allocs=13 alloc_bytes=32640 list_copies=1 list_copy_bytes=8000
// expect-release: allocs=14 alloc_bytes=40832 list_copies=2 list_copy_bytes=16008
// Clones of dead lists and a map over a dead list; without MIR inlining,
// intra-procedural copyelim does not see across `sorted_copy` and `rebuild`.
fn fill(n Int) List[Int] {
	var xs = List[Int]()
	for i in 0..n {
		xs.append(i)
	}
	return xs
}

fn doubled(xs &List[Int]) List[Int] {
	return xs.map(x => x * 2)
}

fn sorted_copy(xs &List[Int]) List[Int] {
	var out = xs.clone()
	out.sort()
	return out
}

fn rebuild(var xs &List[Int]) List[Int] {
	xs.append(1)
	return xs.clone()
}

export fn main() Int {
	a := fill(1000)
	b := doubled(a)
	c := sorted_copy(b)
	var d = c.clone()
	e := rebuild(d)
	return (e.length() - 1001).to_int() or 1
}
