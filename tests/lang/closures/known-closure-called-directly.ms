// conform: tags=closures
// conform: phase=run
// A closure the function builds and never rebinds is called without an indirect call; it
// still sees its captures and writes through a captured `var`.
fn scale(n Int) Int {
	k := 7
	f := fn(x Int) Int => x * k + 1
	var t = 0
	for i in 0..n {
		t += f(i) % 13
	}
	return t
}

fn counts() Int {
	var hits = 0
	bump := fn(by Int) Void {
		hits += by
	}
	bump(2)
	bump(3)
	return hits
}

fn plain() Int {
	twice := fn(x Int) Int => x * 2
	return twice(21)
}

fn shadowed() Int {
	base := 100
	add := fn(x Int) Int => x + base
	var total = 0
	for i in 0..3 {
		total += add(i)
	}
	return total
}

fn main() Int {
	print(scale(1000))
	print(counts())
	print(plain())
	print(shadowed())
	return 0
}
