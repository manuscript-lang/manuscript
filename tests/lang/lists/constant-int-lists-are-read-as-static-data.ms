// conform: tags=lists,tier-core
// conform: phase=run
// A list of Int literals that is only indexed is a view of constant data: a module constant
// read in a loop is neither rebuilt nor leaked, and a copy of it still changes freely.
table := [3, -1, 4, -1, 5, 9, 2, 6, 0x7fffffffffffffff, -9223372036854775807 - 1]

fn pick(i Int) Int {
	return table[i % 10]
}

fn main() Int {
	var total = 0

	for i in 0..2000000 {
		total = (total + pick(i) % 1000003) % 1000003
	}

	print(f"{total}\n")
	print(f"{table[8]} {table[9]} {[10, 20, 30][1]}\n")

	var copy = table.clone()
	copy[0] = 99
	print(f"{copy[0]} {table[0]} {table.length()}\n")

	local := [7, 8, 9]
	var sum = 0
	for k in 0..3 {
		sum += local[k]
	}
	print(f"{sum}\n")
	return 0
}
