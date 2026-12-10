// The lesser, greater and clamped of `Comparable` values, borrowed in place: the one
// body behind every `min`, `max` and `clamp` in the standard library.
import panic from "@std/core.ms"

export fn lesser[T Comparable](hold left, right &T) &T {
	if right.compare(left) < 0 { return right }
	return left
}

export fn greater[T Comparable](hold left, right &T) &T {
	if right.compare(left) > 0 { return right }
	return left
}

export fn clamped[T Comparable](hold value, low, high &T) &T {
	if low.compare(high) > 0 {
		panic("clamp: low must not be greater than high")
	}
	if value.compare(low) < 0 { return low }
	if value.compare(high) > 0 { return high }

	return value
}
