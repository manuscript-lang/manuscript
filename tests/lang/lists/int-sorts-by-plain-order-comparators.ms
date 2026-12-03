// conform: tags=lists,tier-core
// conform: phase=run
// conform: origin=sorting an Int list with comparators that are, or only resemble, the plain order
import print from "@std/core.ms"

fn ascending(left, right Int) Int {
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

fn descending(left, right Int) Int {
	if right < left { return -1 }
	if right > left { return 1 }

	return 0
}

// Not a plain order: ties on the residue keep their input order (a stable sort).
fn by_residue(left, right Int) Int {
	return ascending(left % 4, right % 4)
}

// Greater-than answers zero: equal as far as the sort knows, so nothing moves.
fn lopsided(left, right Int) Int {
	if left < right { return -1 }
	return 0
}

fn sample() List[Int] {
	var out List[Int] = []
	var i = 0

	while i < 40 {
		out.append(i * 7919 % 101 - 50)
		i += 1
	}

	return out
}

fn main() Int {
	xs := sample()
	up := xs.sorted(ascending)
	down := xs.sorted(descending)
	via_lambda := xs.sorted((a, b) => if a < b { -1 } else if a > b { 1 } else { 0 })
	by_mod := xs.sorted(by_residue)
	same := xs.sorted(lopsided)
	var in_place = xs.clone()
	in_place.sort(descending)
	print(up)
	print(down)
	print(via_lambda == up)
	print(in_place == down)
	print(by_mod)
	print(same == xs)
	return 0
}
