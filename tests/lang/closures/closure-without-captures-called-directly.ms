// conform: tags=closures
// conform: phase=run
// A closure that captures nothing gives the same answers when it is called where it is
// built, passed to a function that only calls it, or given to `filter`.
fn apply_to(n Int, f fn(Int) Int) Int {
	var t = 0
	for i in 0..n {
		t += f(i)
	}
	return t
}

fn main() Int {
	square := fn(x Int) Int => x * x
	odd := fn(x Int) Bool => x % 2 == 1
	print(square(7))
	print(apply_to(10, square))
	print(apply_to(10, fn(x Int) Int => x + 100))
	print(odd(3))
	print(odd(4))
	print([1, 2, 3, 4, 5].filter(odd))
	return 0
}
