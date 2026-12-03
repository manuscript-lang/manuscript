// conform: tags=lists
// conform: phase=run
// A negative index counts from the end when it is only known at run time, for a read,
// a write and a nested list; one past either end faults with the index it was given.
fn pick(xs List[Int], i Int) Int => xs[i]

fn main() Int {
	var xs = [10, 20, 30]
	var rows = [[1, 2], [3, 4]]
	n := 0 - 1
	print(pick(xs, n))
	print(pick(xs, 0 - 3))
	xs[n] = 99
	xs[0 - 3] = 11
	print(xs)
	print(rows[n][n])
	rows[0 - 2][0 - 2] = 7
	print(rows)
	print(pick(xs, 0 - 4))
	return 0
}
