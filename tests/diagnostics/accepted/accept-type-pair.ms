// conform: tags=diagnostics
// conform: phase=check
type Pair {
	left Int
	right Int
}

fn hash(pair &Pair) Int => return pair.hash()
// expect-exit: 0
