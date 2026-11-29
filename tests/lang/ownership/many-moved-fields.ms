// conform: tags=ownership,tier-core
// conform: phase=run
type Door {
	name String
}

fn move Door.close() Void! {
	print(f"close {self.name}")
	return ok(void)
}

type Six {
	a, b, c, d, e, f Door
}

fn take_five(move s Six) List[Door] {
	var xs List[Door] = []
	xs.append(s.a)
	xs.append(s.b)
	xs.append(s.c)
	xs.append(s.d)
	xs.append(s.e)
	return xs
}

fn main() Void {
	xs := take_five(
		Six(Door("a"), Door("b"), Door("c"), Door("d"), Door("e"), Door("f"))
	)
	print(f"kept {xs.length()}")
}
// expect-exit: 0
// expect-stdout: close f
// expect-stdout: kept 5
// expect-stdout: close e
// expect-stdout: close d
// expect-stdout: close c
// expect-stdout: close b
// expect-stdout: close a
