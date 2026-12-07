// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Stat {
	count, sum Int
}

test "repeated entry updates read the current entry" {
	var stats Map[Int, Stat] = {}

	for i in 0..3000 {
		k := i % 700
		if not stats.contains(k) { stats[k] = Stat(0, 0) }
		stats[k].count += 1
		stats[k].sum += i
		if i > stats[k].sum { stats[k].sum = i }
	}

	var count = 0
	var sum = 0

	for e in stats.entries() {
		count += e.value.count
		sum += e.value.sum
	}

	expect_equal(count, 3000)?
	expect_equal(sum, 4498500)?
}

test "an insert between two lookups of one key does not reuse a stale entry" {
	var m Map[Int, Stat] = {}
	m[0] = Stat(1, 1)
	m[0].count += 1
	for i in 1..2000 { m[i] = Stat(i, i) }
	m[0].count += 1
	expect_equal(m[0].count, 3)?
	expect_equal(m[1999].sum, 1999)?
}

test "a removed key is gone after an update" {
	var m Map[Int, Stat] = {}
	m[1] = Stat(1, 1)
	m[1].count += 1
	m.remove(1)
	expect_equal(m.contains(1), false)?
}

test "contains then update takes the present and absent paths with string keys" {
	var seen Map[String, Stat] = {}

	for i in 0..2000 {
		name := f"user-{i % 300}"
		if not seen.contains(name) { seen[name.clone()] = Stat(0, 0) }
		seen[name].count += 1
		seen[name].sum += i
	}

	var count = 0
	var sum = 0

	for e in seen.entries() {
		count += e.value.count
		sum += e.value.sum
	}

	expect_equal(seen.length(), 300)?
	expect_equal(count, 2000)?
	expect_equal(sum, 1999000)?
}

test "contains guarding an update of a different key" {
	var m Map[Int, Stat] = {}
	m[1] = Stat(1, 1)

	for i in 0..50 {
		if not m.contains(i) { m[i] = Stat(0, 0) }
		m[1].count += 1
	}

	expect_equal(m[1].count, 51)?
	expect_equal(m.length(), 50)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
