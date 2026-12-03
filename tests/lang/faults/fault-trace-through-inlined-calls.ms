// conform: tags=faults
// conform: phase=run
// A fault inside calls the optimizer inlines, and inside a recursion it unrolls into itself,
// still reports every frame: `add`, `mid` and `main`, then each level of `down`.
fn add(a, b Int) Int {
	return a + b
}

fn mid(n Int) Int {
	return add(n, 9223372036854775807)
}

fn down(n, acc Int) Int {
	if n == 0 { return mid(acc) }
	return down(n - 1, acc + 1) + 0
}

fn main() Int {
	print(down(5, 3))
	return 0
}
