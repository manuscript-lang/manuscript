// conform: tags=diagnostics
// conform: phase=check
type Pair[A, B] {
	first A
	second B
}

fn swap[A, B](pair &Pair[A, B]) Pair[B, A] {
	return Pair(pair.second, pair.first)
}

fn wrap[T](pair &Pair[List[T], Int]) Pair[List[T], Int] {
	return Pair(pair.first, pair.second)
}

fn take[A, B](pair Pair[A, B]) Pair[A, Int] {
	return Pair(pair.first, 1)
}
// expect-error: MS3000 9:12 cannot move borrowed value `pair` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 13:12 cannot move borrowed value `pair` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
