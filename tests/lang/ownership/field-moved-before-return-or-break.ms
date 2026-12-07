// conform: tags=ownership,tier-core
// conform: phase=run
type Source {
	pos Int
}

type Drawn {
	value Int
	source Source
}

fn draw(move source Source, n Int) Drawn {
	return Drawn(n, source)
}

fn through(make fn(move Source) Drawn, move start Source) Source {
	var cursor = start
	var n = 0

	while n < 3 {
		drawn := draw(cursor, n)

		if drawn.value == 1 {
			cursor = drawn.source
			break
		}

		next := make(drawn.source)
		cursor = next.source
		n += 1
	}

	return cursor
}

fn pick(move s Source, low Int) Source {
	first := draw(s, low)

	if first.value == 0 {
		second := draw(first.source, 5)
		return second.source
	}

	third := draw(first.source, 7)
	return third.source
}

fn main() Void {
	print(through(s => Drawn(1, s), Source(4)).pos)
	print(pick(Source(2), 0).pos)
}
// expect-exit: 0
// expect-stdout: 4
// expect-stdout: 2
