// conform: tags=closures
// conform: phase=run
// A closure passed to a function that only calls it: the same answers as a call through
// the closure, with a capture, a captured `var` written through, a plain function value,
// and a fault in the function itself reported under the function's own name.
fn apply_all(n Int, f fn(Int) Int) Int {
	var t = 0
	for i in 0..n {
		t += f(i) % 13
	}
	return t
}

fn fold(xs &List[Int], init Int, step fn(Int, Int) Int) Int {
	var acc = init
	for x in xs {
		acc = step(acc, x)
	}
	return acc
}

fn double(x Int) Int => x * 2

fn grow(n Int, f fn(Int) Int) Int {
	return f(n) + 9223372036854775807
}

fn main() Int {
	k := 7
	var hits = 0
	bump := fn(x Int) Int {
		hits += 1
		return x * k + 1
	}
	print(apply_all(1000, fn(x Int) Int => x * k + 1))
	print(apply_all(1000, bump))
	print(hits)
	print(fold([1, 2, 3, 4], 10, (a, b) => a + b * k))
	print(apply_all(10, double))
	print(grow(1, double))
	return 0
}
