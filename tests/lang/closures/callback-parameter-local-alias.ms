// conform: tags=closures,functions,tier-core
// conform: phase=run
// A plain callback parameter is borrowed, so a local name for it is a second name for
// the caller's closure: the caller still owns the closure and can call it again.
type Box {
	label String
}

fn good_sync(f fn() UInt) UInt {
	g := f
	return g()
}

fn twice(f fn(UInt) UInt, n UInt) UInt {
	g := f
	h := g
	return h(g(n))
}

fn pick(a, b fn() String, first Bool) String {
	chosen := a
	if first {
		return chosen()
	}

	other := b
	return other()
}

fn main() Void {
	s := "ok".clone()
	box := Box(label: "boxed".clone())
	h := () => s.length()
	print(good_sync(h))
	print(good_sync(h))
	print(good_sync(() => box.label.length()))
	print(h())

	k UInt := 3
	print(twice(x => x + k + s.length(), 1))
	print(pick(() => s.clone(), () => box.label.clone(), true))
	print(pick(() => s.clone(), () => box.label.clone(), false))
	print(s)
	print(box.label)
}
// expect-exit: 0
// expect-stdout: 2
// expect-stdout: 2
// expect-stdout: 5
// expect-stdout: 2
// expect-stdout: 11
// expect-stdout: ok
// expect-stdout: boxed
// expect-stdout: ok
// expect-stdout: boxed
