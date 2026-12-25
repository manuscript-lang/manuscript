// conform: tags=types,tier-core
// conform: phase=check
// Regression test: mutual polymorphic recursion across distinct functions
// must be detected even when functions share identical type signatures.

fn f[T](x Int) Int {
	if x <= 0 { return 0 }
	return g[T](x - 1)
}

fn g[T](x Int) Int {
	return h[T](x)
}

fn h[T](x Int) Int {
	return f[List[T]](x)
}

fn main() Int {
	return f[Int](1)
}
// expect-error: MS3040 16:12 recursive generic applications must preserve their parameters; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])
// expect-error: MS3040 8:12 recursive generic applications must preserve their parameters; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])
// expect-error: MS3040 12:12 recursive generic applications must preserve their parameters; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])
