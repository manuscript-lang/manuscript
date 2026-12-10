// conform: tags=diagnostics
// conform: phase=check
fn largest[T Comparable](xs &List[T]) T {
	return xs[0].clone()
}
// expect-error: MS2001 4:18 unknown or ambiguous member clone on T; no bound of T declares it: add `Clonable` to its bounds, as in `[T Comparable & Clonable]`, or call it on a concrete type
