// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn chain(xs &List[Int], k Int) Int {
	return xs.map(x => x * k).filter(x => x % 3 == 0).map(x => x + 1).sum()
}

fn counted(n Int) UInt {
	var total UInt = 0
	for r in 0..n {
		total += (0..r).map(x => x * 2).filter(x => x % 4 == 0).length()
	}
	return total
}

test "a map, filter and sum chain gives the staged answer" {
	expect_equal(chain([1, 2, 3, 4, 5, 6], 3), 69)?
}

test "an empty source and a filter that keeps nothing give zero" {
	expect_equal(chain([], 7), 0)?
	expect_equal(chain([1, 2, 4], 1), 0)?
}

type Row {
	id Int
	name String
}

test "a chain inside a loop builds each pass from nothing" {
	expect_equal(counted(6), 9)?
}

test "record and string filter-map-sum chains agree with staged evaluation" {
	rows := [Row(0, "alpha"), Row(1, "b"), Row(3, "gamma"), Row(4, "delta")]
	expect_equal(rows.filter(r => r.id % 3 == 0).map(r => r.name.length()).sum(), 10)?
	expect_equal(rows.filter(r => r.id > 10).map(r => r.name.length()).sum(), 0)?

	words := "the quick brown fox jumps over the lazy dog".split(" ")
	expect_equal(words.filter(w => w.length() > 3).map(w => w.length()).sum(), 23)?
	expect_equal(words.filter(w => w.length() > 20).map(w => w.length()).sum(), 0)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
