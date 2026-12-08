// conform: tags=lists,tier-core
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn at(xs List[Int], i Int) Int {
	return xs[i]
}

fn put(var xs List[Int], i, v Int) Void {
	xs[i] = v
}

// An index inside the list is one unsigned comparison; a negative one is out of range.
test "an index inside the list reads and writes" {
	xs := [10, 20, 30, 40]
	expect_equal(at(xs, 0), 10)?
	expect_equal(at(xs, 3), 40)?
	expect_equal(at(xs, xs.length() - 1), 40)?
	expect_equal(xs.last(), 40)?

	var ys = [1, 2, 3]
	put(ys, 0, 7)
	put(ys, ys.length() - 1, 9)
	expect_equal(ys, [7, 2, 9])?
}

test "an index past either end faults" {
	xs := [1, 2, 3]
	message := expect_fault(() => { void at(xs, 3) })?
	expect_contains(message, "index 3 out of range for length 3")?

	message2 := expect_fault(() => { void at(xs, -1) })?
	expect_contains(message2, "index -1 out of range for length 3")?

	big := expect_fault(() => { void at(xs, 9223372036854775807) })?
	expect_contains(big, "index")?

	low := expect_fault(() => { void at(xs, -9223372036854775807 - 1) })?
	expect_contains(low, "index")?

	var zs = [1]
	small := expect_fault(() => { put(zs, -1, 0) })?
	expect_contains(small, "index")?
}

test "get_or, set, insert, remove, swap and slice reject a negative index" {
	var xs = [1, 2, 3]
	expect_equal(xs.get_or(-1, 0), 0)?

	set_fault := expect_fault(() => { xs.set(-1, 9) })?
	expect_contains(set_fault, "List.set: index must be between 0 and 2, found -1")?

	insert_fault := expect_fault(() => { xs.insert(-1, 9) })?
	expect_contains(insert_fault, "List.insert: index must be between 0 and 3, found -1")?

	remove_fault := expect_fault(() => { xs.remove(-1) })?
	expect_contains(remove_fault, "List.remove: index must be between 0 and 2, found -1")?

	swap_fault := expect_fault(() => { xs.swap(0, -1) })?
	expect_contains(swap_fault, "List.swap: index must be between 0 and 2, found -1")?

	expect_equal(xs, [1, 2, 3])?
	expect_equal(xs.slice(-1, 3).is_error(), true)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
