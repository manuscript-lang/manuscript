// conform: tags=closures,control-flow,faults,lists,modules,mutation,stdlib-testing,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/list-items-cache.ms
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn grow(var values &List[Int]) Void {
	values.append(values.length().to_int() or 0)
}

test "indexed loops over a list read and write through the shared storage" {
	var flags = [true, true, true, true, true, true]
	var i UInt = 2

	while i < flags.length() {
		flags.set(i, false)
		i += 2
	}

	expect_equal(flags, [true, true, false, true, false, true])?
}

test "an index counted back from the length inside a cached loop" {
	values := [10, 20, 30]
	var total = 0
	var i UInt = 1

	while i <= 3 {
		total += values[values.length() - i]
		i += 1
	}

	expect_equal(total, 60)?
}

test "a list that grows inside the loop is read through its current storage" {
	var values = [1, 2, 3]
	var seen = 0
	var i UInt = 0

	while i < 6 {
		seen += values[i % values.length()]
		if i < 3 {
			grow(values)
		}
		i += 1
	}

	expect_equal(values.length(), 6)?
	expect_equal(seen, 1 + 2 + 3 + 3 + 4 + 5)?
}

test "appending directly inside the loop is visible to later reads" {
	var values = [1]
	var i UInt = 0
	var total = 0

	while i < 4 {
		total += values[i]
		values.append((i + 2).to_int() or 0)
		i += 1
	}

	expect_equal(total, 1 + 2 + 3 + 4)?
}

test "rebinding the list inside the loop selects the new storage" {
	var values = [1, 2, 3]
	other := [10, 20, 30]
	var total = 0
	var i UInt = 0

	while i < 3 {
		total += values[i]
		values = other.clone()
		i += 1
	}

	expect_equal(total, 1 + 20 + 30)?
}

test "nested loops share one cached list" {
	grid := [[1, 2], [3, 4]]
	var total = 0
	var row = 0

	while row < 2 {
		var column = 0

		while column < 2 {
			total += grid[row][column]
			column += 1
		}

		row += 1
	}

	expect_equal(total, 10)?
}

test "an out of range read or write inside a cached loop faults" {
	var values = [1, 2, 3]

	read := expect_fault(
		() => {
			var i UInt = 0
			var total = 0

			while i < 5 {
				total += values[i]
				i += 1
			} void total
		}
	)?

	expect_contains(read, "out of range")?

	write := expect_fault(
		() => {
			var i UInt = 0

			while i < 5 {
				values.set(i, 0)
				i += 1
			} }
	)?

	expect_contains(write, "List.set")?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
