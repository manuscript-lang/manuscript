// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn filled_sum() Int {
	var values List[Int] = []
	var i = 0

	while i < 100 {
		values.append(i)
		i += 1
	}

	var sum = values.sum()
	return sum
}

fn conditional_length(flag Bool) UInt {
	var values List[Int] = []
	var i = 0

	while i < 100 {
		if flag {
			values.append(i)
		}
		i += 1
	}

	return values.length()
}

fn self_overflow() Int {
	var values = [0]
	var i = 0

	while i < 2 {
		values.append(values[values.length() - 1] + 9223372036854775807)
		i += 1
	}

	return values[values.length() - 1]
}

fn peer_overflow() Int {
	var values = [0]
	var peer = [9223372036854775807]
	var i = 0

	while i < 2 {
		values.append(peer[peer.length() - 1])
		peer.append(values[values.length() - 1] + 1)
		i += 1
	}

	return peer[peer.length() - 1]
}

fn prefix_overflow() Int {
	values := [9223372036854775807, 1, -1]
	var sum = values.sum()
	return sum
}

fn optional_overflow(default Int) Int {
	values := [9223372036854775807]
	var sum = 0
	for value in values {
		sum += values.get_or(0, default)
	}
	return sum + 1
}

fn effect(var visits List[Int], value Int) Int {
	visits.append(value)
	return value
}

fn effect_index(var visits List[Int], value UInt) UInt {
	visits.append(value.to_int() or 0)
	return value
}

fn mutated_alias() Int {
	values := [0]
	var alias = values.clone()
	alias.set(0, 9223372036854775807)

	var sum = values.sum()
	return sum + 1
}

test "closed list scalar summaries preserve sums and lengths" {
	expect_equal(filled_sum(), 4950)?
	expect_equal(conditional_length(flag: true), 100)?
	expect_equal(conditional_length(flag: false), 0)?

	empty List[Int] := []
	var sum = empty.sum()
	expect_equal(sum, 0)?
	expect_equal(empty.length(), 0)?
}

test "closed list reads preserve defaults and evaluation order" {
	values := [10, 20]
	var visits List[Int] = []
	(
		expect_equal(
			values.get_or(default: effect(visits, 7), index: effect_index(visits, 0)),
			10
		)?
	)
	expect_equal(values.get_or(values.length() - 1, effect(visits, 8)), 20)?
	expect_equal(values.get_or(3, effect(visits, 9)), 9)?
	expect_equal(visits, [7, 0, 8, 9])?
}

test "recursive appends keep overflow checks" {
	(
		expect_contains(
			expect_fault(() => _ignored := self_overflow())?, "Int overflow;"
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := peer_overflow())?, "Int overflow;"
		)?
	)
}

test "list prefixes and nullable defaults keep overflow checks" {
	(
		expect_contains(
			expect_fault(() => _ignored := prefix_overflow())?, "Int overflow;"
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := optional_overflow(1))?, "Int overflow;"
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := optional_overflow(0))?, "Int overflow;"
		)?
	)
}

test "a changed copy leaves the original list alone" {
	expect_equal(mutated_alias(), 1)?
}

test "append during traversal retains initial-length semantics" {
	var values = [1, 2, 3]
	var sum = 0

	for value in values.clone() {
		sum += value
		values.append(9)
	}

	expect_equal(sum, 6)?
	expect_equal(values.length(), 6)?
}

fn reordered_default_overflow() Int {
	values := [0]
	var sum = 0
	for value in values {
		sum += values.get_or(default: 9223372036854775807, index: 2)
	}
	return sum + 1
}

fn scalar_append_overflow() Int {
	var values List[Int] = []
	var carry = 0
	var i = 0

	while i < 2 {
		values.append(carry)
		carry = 9223372036854775807
		i += 1
	}

	var sum = values.sum()
	return sum + 1
}

fn match_length() UInt {
	var values List[Int] = []

	_ignored := match present(1) {
		n => {
			values.append(n)
			n
		}
		null => 0
	}

	return values.length()
}

fn singleton(var values List[Int]) List[Int] {
	values.append(1)
	return values.clone()
}

fn default_length() UInt {
	var values List[Int] = []
	callback := fn(value List[Int] = singleton(values)) UInt => value.length()
	_ignored := callback()
	return values.length()
}

test "reordered defaults and scalar append dependencies keep overflow checks" {
	(
		expect_contains(
			expect_fault(() => _ignored := reordered_default_overflow())?,
			"Int overflow;"
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := scalar_append_overflow())?, "Int overflow;"
		)?
	)
}

test "hidden match and default mutations invalidate lengths" {
	expect_equal(match_length(), 1)?
	expect_equal(default_length(), 1)?
}

fn literal_length_sum() UInt {
	values := [1, 2, 3]
	var sum UInt = 0
	var i = 0

	while i < 321 {
		sum += values.length()
		i += 1
	}

	return sum
}

test "constant length keeps its local valid through partial polling chunks" {
	expect_equal(literal_length_sum(), 963)?
}

fn present[T](hold value T) &T? {
	return value
}
// expect-exit: 0
// expect-tests: passed=9 failed=0
