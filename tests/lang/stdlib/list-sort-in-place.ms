// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

// `sort` in place of plain elements runs a sort compiled with its comparator (or the integer sort
// for an Int order); these pin its results and stability against the runtime sort's
// contract.
type Pair {
	key, id Int
}

type Named {
	name String
	rank Int
}

test "Ints ascending and descending" {
	var xs = [5, 3, 9, 1, 3, -4]
	xs.sort()
	expect_equal(xs, [-4, 1, 3, 3, 5, 9])?
	xs.sort((a, b) => b.compare(a))
	expect_equal(xs, [9, 5, 3, 3, 1, -4])?
}

test "Floats" {
	var xs = [2.5, -1.0, 3.25, 0.0]
	xs.sort()
	expect_equal(xs, [-1.0, 0.0, 2.5, 3.25])?
}

test "records keep the order of equal keys" {
	var ps = [Pair(2, 0), Pair(1, 1), Pair(2, 2), Pair(0, 3), Pair(1, 4)]
	ps.sort((a, b) => a.key - b.key)

	var ids = List[Int]()
	for p in ps {
		ids.append(p.id)
	}
	expect_equal(ids, [3, 1, 4, 0, 2])?
}

test "a comparator that captures" {
	base := 10
	var xs = [13, 2, 27, 8]
	xs.sort((a, b) => (a % base) - (b % base))
	expect_equal(xs, [2, 13, 27, 8])?
}

test "a long list ends ordered" {
	var xs = List[Int]()
	for i in 0..5000 {
		xs.append((i * 7919) % 5003)
	}
	xs.sort((a, b) => a.compare(b))

	var ordered = true
	for i in 1..xs.length() {
		if xs[i - 1] > xs[i] { ordered = false }
	}
	expect_true(ordered)?
}

test "Strings and records that own memory" {
	var ss = ["pear", "apple", "fig", "apple", "kiwi"]
	ss.sort()
	expect_equal(ss, ["apple", "apple", "fig", "kiwi", "pear"])?

	var ns = [Named("b", 2), Named("a", 1), Named("c", 2), Named("d", 0)]
	ns.sort((x, y) => x.rank - y.rank)

	var names = List[String]()
	for n in ns {
		names.append(n.name.clone())
	}
	expect_equal(names, ["d", "a", "b", "c"])?
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
