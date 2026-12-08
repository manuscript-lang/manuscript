// conform: tags=ownership,tier-core
// conform: phase=check
// A loop over a list that is still needed afterwards, borrowed, or inside an outer loop
// borrows its elements, so handing on an element's field requires `.clone()`.
type Slot {
	value String
	other List[Int]
}

fn used_after() String {
	taken := [Slot("a", [1])]
	var out = ""
	for s in taken {
		out = s.value
	}
	print(taken.length())
	return out
}

fn borrowed_param(taken List[Slot]) String {
	for s in taken {
		return s.value
	}
	return ""
}

fn inside_outer_loop(move taken List[Slot], cond Bool) String {
	var i = 0

	while i < 2 {
		for s in taken {
			if cond {
				return s.value
			}
		}
		i += 1
	}

	return ""
}
// expect-error: MS3000 24:12 this function returns a reference into its arguments at 22:18 but a new value here; return a new value on every path, or a borrow on every path (`&` result)
// expect-error: MS3000 14:17 `s.value` belongs to `s`, so a new owner would get a hidden copy; use it in place, or write `s.value.clone()` only if a second owner is truly needed
// expect-error: MS3000 22:18 `s.value` belongs to `s`, so a new owner would get a hidden copy; use it in place, or write `s.value.clone()` only if a second owner is truly needed
// expect-error: MS3000 33:26 `s.value` belongs to `s`, so a new owner would get a hidden copy; use it in place, or write `s.value.clone()` only if a second owner is truly needed
