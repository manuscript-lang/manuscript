// conform: tags=lists,faults,perf,tier-core
// conform: phase=run
// conform: origin=range pass: relational bounds proofs
import stdout from "@std/io/io.ms"

fn next_sum(a &List[Int]) Int {
	var t = 0
	for i in 0..a.length() {
		if i + 1 < a.length() { t += a[i + 1] }
	}
	return t
}

fn mirror(a &List[Int]) Int {
	var b = a.clone()

	for i in 0..b.length() / 2 {
		j := b.length() - 1 - i
		t := b[i]
		b[i] = b[j]
		b[j] = t
	}

	return b[0] * 100 + b[b.length() - 1]
}

fn stride(a &List[Int]) Int {
	var t = 0
	for i in 0..a.length() / 3 {
		t = t + a[i * 3] + a[i * 3 + 2]
	}
	return t
}

fn search(a &List[Int], want Int) UInt? {
	var lo UInt = 0
	var hi = a.length()

	while lo < hi {
		mid := lo + (hi - lo) / 2
		if a[mid] == want {
			return mid
		}

		if a[mid] < want {
			lo = mid + 1
		} else {
			hi = mid
		}
	}

	return null
}

fn nested(g &List[List[Int]]) Int {
	var t = 0
	for i in 0..g.length() {
		for j in 0..g[i].length() {
			t += g[i][j]
		}
	}
	return t
}

fn found(at UInt?) String {
	if at == null { return "-1" }
	return f"{at}"
}

fn checked(a &List[Int], i UInt) Int {
	return a.get_or(index: i, -1)
}

fn main() Void {
	a := [3, 1, 4, 1, 5, 9, 2, 6]
	void stdout().write(
		f"{next_sum(a.clone())} {mirror(a.clone())} {stride(a.clone())}\n"
	)
	void stdout().write(
		f"{found(search([1, 3, 5, 7, 9, 11], 7))} {found(search([1, 3, 5, 7, 9, 11], 4))} {found(search([], 1))}\n"
	)
	void stdout().write(f"{nested([[1, 2, 3], [], [4, 5]])} {nested([])}\n")
	void stdout().write(
		f"{next_sum([])} {next_sum([5])} {stride([1, 2])} {checked(a.clone(), 7)}\n"
	)
}
// expect-exit: 0
// expect-stdout: 28 603 17
// expect-stdout: 3 -1 -1
// expect-stdout: 15 0
// expect-stdout: 0 0 0 6
