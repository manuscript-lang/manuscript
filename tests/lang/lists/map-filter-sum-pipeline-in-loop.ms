// conform: tags=lists,tier-core
// conform: phase=run
// A map, filter and sum pipeline run in a loop of a function that calls nothing else
// gives the same sums as the loops written out.
fn pipeline(n Int) Int {
	k := 7
	xs := (0..1000).map(x => x * k)
	var t = 0
	for _r in 0..n {
		t += xs.map(x => x + k).filter(x => x % 3 == 0).sum()
	}
	return t
}

fn by_hand(n Int) Int {
	var t = 0

	for _r in 0..n {
		for i in 0..1000 {
			y := i * 7 + 7
			if y % 3 == 0 { t += y }
		}
	}

	return t
}

fn main() Int {
	print(f"{pipeline(3)} {by_hand(3)} {pipeline(0)}")
	return 0
}
