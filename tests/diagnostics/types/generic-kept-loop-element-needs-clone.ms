// conform: tags=generics,ownership,tier-core
// conform: phase=check
// A generic body that keeps a borrowed `T` writes `.clone()` (with `T Clonable`), as concrete code does; a type set of
// plain values (`T Count`) copies nothing and needs none.
type Count = Int | Float

fn last[T](xs &List[T]) T? {
	var best T? = null
	for x in xs {
		best = x
	}
	return best
}

fn largest[T Count](xs &List[T]) T {
	var best T = 0
	for x in xs {
		best = x
	}
	return best
}

fn main() Void {
	print(last(["a"]) or "-")
	print(largest([1, 2]))
}
// expect-error: MS3000 12:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
