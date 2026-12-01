// conform: tags=ownership,control-flow,tier-core
// conform: phase=run
// A field read at the last use of an owned loop element (over a consumed list) or of a
// `var` match payload moves out of its record without copying; remaining elements and
// fields are released cleanly.
type Slot {
	value String
	other List[Int]
}

fn take_move(move taken List[Slot]) String {
	for s in taken {
		return s.value
	}
	return "none"
}

fn take_local() String {
	taken := [Slot("local", [1, 2]), Slot("second", [3])]
	for s in taken {
		return s.value
	}
	return "none"
}

fn take_var(cond Bool) String {
	var taken = [Slot("first", [1, 2]), Slot("second", [3])]
	if cond {
		for s in taken {
			if s.value == "second" {
				return s.value
			}
		}
	}
	return "none"
}

fn take_all_var() List[String] {
	var taken = [Slot("a", [1]), Slot("b", [2])]
	var out List[String] = []
	for s in taken {
		out.append(s.value)
	}
	return out
}

fn take_ok(move taken List[Slot]) String! {
	for s in taken {
		return ok(s.value)
	}
	return ok("none")
}

fn make_slots() List[Slot] {
	return [Slot("fresh", [1, 2])]
}

fn take_fresh() String {
	for s in make_slots() {
		return s.value
	}
	return "none"
}

fn take_var_match(cond Bool) String {
	var taken Slot? = Slot("matched", [1, 2])
	var out = "other"

	if cond {
		match taken {
			null => out = "null"
			s => out = s.value
		}
	}

	return out
}

fn main() Void {
	print(take_move([Slot("param", [1])]))
	print(take_local())
	print(take_var(true))
	print(take_var(false))
	print(take_all_var().join(","))
	print(take_ok([Slot("okval", [1])]).get_or("err"))
	print(take_fresh())
	print(take_var_match(true))
	print(take_var_match(false))
}
// expect-exit: 0
// expect-stdout: param
// expect-stdout: local
// expect-stdout: second
// expect-stdout: none
// expect-stdout: a,b
// expect-stdout: okval
// expect-stdout: fresh
// expect-stdout: matched
// expect-stdout: other
