// conform: tags=diagnostics
// conform: phase=check
type Pair[A, B] {
	first A
	second B
}

fn swap[A, B](pair Pair[A, B]) Pair[B, A] {
	return Pair(pair.second, pair.first)
}

fn wrap[T](pair Pair[List[T], Int]) Pair[List[T], Int] {
	return Pair(pair.first, pair.second)
}

fn take[A, B](move pair Pair[A, B]) Pair[A, Int] {
	return Pair(pair.first, 1)
}
// expect-error: MS3000 9:22 `pair.second` belongs to `pair`, so a new owner would get a hidden copy; use it in place, or write `pair.second.clone()` only if a second owner is truly needed
// expect-error: MS3000 9:35 `pair.first` belongs to `pair`, so a new owner would get a hidden copy; use it in place, or write `pair.first.clone()` only if a second owner is truly needed
// expect-error: MS3000 13:22 `pair.first` belongs to `pair`, so a new owner would get a hidden copy; use it in place, or write `pair.first.clone()` only if a second owner is truly needed
