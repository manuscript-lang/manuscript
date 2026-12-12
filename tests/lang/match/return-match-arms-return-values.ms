// conform: tags=match,ownership,tier-core
// conform: phase=run
// conform: origin=return match hands each arm value back like return in the arm

type Door { n Int }

type Box {
	d, e Door
}

enum K {
	X
	Y
}

fn pick(hold b &Box, k K) &Door {
	return match k {
		X => b.d
		Y => b.e
	}
}

fn make(k K) Door {
	return match k {
		X => Door(1)
		Y => Door(2)
	}
}

fn main() Void {
	b := Box(Door(5), Door(6))
	k := pick(b, K.Y)
	m := make(K.X)
	print(k.n.to_string() + m.n.to_string())
}
// expect-exit: 0
// expect-stdout: 61
