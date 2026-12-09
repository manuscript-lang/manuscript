// Functions another module calls. In a Debug build they are compiled apart from their
// callers, so each side knows the other only by its signature.
export interface Shape {
	fn sides() Int
}

export type Square { extra Int }

fn Square.sides() Int { return 4 + self.extra }

export type Wrapped {
	inner Shape
	extra Int
}

fn Wrapped.sides() Int { return self.inner.sides() + self.extra }

// Returns an array of values that own storage.
export fn pair(n Int) Array[String, 2] {
	return [f"a{n}", f"b{n}"]
}

// Takes the shape for good; faults when `n` is zero.
export fn grow(move shape Shape, n Int) Shape {
	return Wrapped(inner: shape, extra: 10 / n)
}
