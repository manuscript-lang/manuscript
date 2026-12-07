// conform: tags=closures,lists,tier-core
// conform: phase=run
fn each(f fn(move Int) Void) Void {
	f(100)
}

// A method value of a `var` list borrows the variable: a callee that calls it changes
// the caller's list.
fn main() Void {
	var xs = [1]
	each(xs.append)
	each(xs.append)
	print(xs)
}
