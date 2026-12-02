fn f(n Int) Int => f(n - 1)

fn g(n Int) Int {
	if n == 0 { return 0 }
	return g(n - 1)
}

fn h(n Int) Int {
	x := h(n - 1)
	return x
}

fn k(n Int) Int! {
	v := k(n)?
	return ok(v)
}

fn main() Void {
	print(f(1))
}
