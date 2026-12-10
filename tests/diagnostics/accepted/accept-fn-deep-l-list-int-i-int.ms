// conform: tags=diagnostics
// conform: phase=check
fn deep(l &List[Int], i Int) Int {
	return l[i]
}

export fn main() Int {
	return deep(l: [1], i: 5)
}
// expect-exit: 0
