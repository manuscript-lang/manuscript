// conform: tags=diagnostics
// conform: phase=check
fn double(n Int) Int {
	return n * 2
}

fn f() UInt {
	return [1, 2].map(double).length()
}
// expect-exit: 0
