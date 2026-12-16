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

fn borrowed_param(taken &List[Slot]) String {
	for s in taken {
		return s.value
	}
	return ""
}

fn inside_outer_loop(taken List[Slot], cond Bool) String {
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
// expect-error: MS3000 22:9 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
