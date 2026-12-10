// conform: tags=lists
// conform: phase=run
// A chain of `map`, `filter` and `sum` gives the answers the staged lists would: with
// a capture, an empty source, a stage that keeps nothing, a chain over a list built
// by a loop, a stage that prints (the prints keep their order), and a list that is
// read twice or leaves the function (neither is fused).
fn chain(xs &List[Int], k Int) Int {
	return xs.map(x => x + k).filter(x => x % 3 == 0).sum()
}

fn doubled(n Int) Int {
	xs := (0..n).map(x => x * 2)
	var t = 0
	for x in xs.map(x => x + 1).filter(x => x % 4 == 1) {
		t += x
	}
	return t
}

fn twice(xs &List[Int]) Int {
	ys := xs.map(x => x * 3)
	return ys.sum() + (ys.length().to_int() or 0)
}

fn loud(xs &List[Int]) Int {
	return xs.map(
		x => {
			print(f"map {x}")
			return x + 1
		}
	).filter(
		x => {
			print(f"filter {x}")
			return x % 2 == 0
		}
	).sum()
}

fn main() Int {
	print(chain([1, 2, 3, 4, 5, 6, 7, 8, 9], 5))
	print(chain([], 5))
	print(chain([1, 1, 1], 0))
	print(doubled(1000))
	print(twice([1, 2, 3]))
	print(loud([1, 2, 3]))
	return 0
}
