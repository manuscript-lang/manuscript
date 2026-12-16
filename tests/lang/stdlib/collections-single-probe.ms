// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	SortedSet from "@std/collections/sorted.ms",
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Key {
	rank Int
	label String
}

fn Key.compare(other &Key) Int { return self.rank.compare(other.rank) }

test "sorted sets retain the original equal member" {
	var values = SortedSet[Key]()
	values.add(Key(1, "original"))
	values.add(Key(1, "replacement"))

	kept := values.first() or panic("missing member")
	expect_equal(kept.label, "original")?
	expect_equal(values.length(), 1)?
}

test "lazy defaults call once and preserve order through growth" {
	var values = Map[Int, Int]()
	var calls List[Int] = []

	create := fn(key &Int) {
		calls.append(key)
		return key + 7
	}

	for key in 0..2000 { values.add_default_from(key, create) }
	for key in 0..2000 { values.add_default_from(key, create) }
	expect_equal(calls.length(), 2000)?
	expect_equal(values.keys().map(key => key.clone()), calls)?
	expect_equal(values.get(1999), 2006)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
