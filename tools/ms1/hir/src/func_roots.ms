// The outermost function that holds a position of the source: a closure's body belongs
// to the function that holds it, and every instance of a generic function shares the
// span of its source, so they share one root.
import HirModule from "./hir.ms"

// The functions of one file that no other function of the file contains, by start.
export type Roots {
	starts, ends, funcs List[Int]
}

fn contains(outer, inner Int, hir &HirModule) Bool {
	a := hir.funcs[outer].span
	b := hir.funcs[inner].span
	return (
		a.file == b.file and a.start <= b.start and b.end <= a.end
		and (a.start != b.start or a.end != b.end or outer < inner)
	)
}

// The outermost functions of each file of `hir`.
export fn roots_by_file(hir &HirModule, files Int) List[Roots] {
	var roots = (0..files).map(_f => Roots([], [], []))
	var order = (0..hir.funcs.length().to_int_wrapping()).map(i => i)
	order.sort(
		(
			a, b
		) => hir.funcs[a].span.start.to_int() - hir.funcs[b].span.start.to_int()
	)

	for i in order {
		span := hir.funcs[i].span
		file := span.file.to_int()
		if file >= files { continue }

		last := roots[file].funcs.length().to_int_wrapping() - 1
		if last >= 0 and contains(roots[file].funcs[last], i, hir) { continue }

		roots[file].starts.append(span.start.to_int())
		roots[file].ends.append(span.end.to_int())
		roots[file].funcs.append(i)
	}

	return roots
}

// The outermost function of `file` that holds `offset`, or -1.
export fn root_at(roots &List[Roots], file, offset Int) Int {
	if file >= roots.length().to_int_wrapping() { return -1 }

	r := roots[file]
	var lo = 0
	var hi = r.funcs.length()

	while lo < hi.to_int_wrapping() {
		mid := (lo + hi.to_int_wrapping()) / 2

		if r.starts[mid] <= offset { lo = mid + 1 } else { hi = mid.to_uint64_wrapping() }
	}

	if lo == 0 or offset >= r.ends[lo - 1] { return -1 }

	return r.funcs[lo - 1]
}
