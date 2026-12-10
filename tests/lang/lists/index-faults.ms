// conform: tags=lists,tier-core
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn at(xs &List[Int], i UInt) Int {
	return xs[i]
}

fn put(var xs &List[Int], i UInt, v Int) Void {
	xs[i] = v
}

test "an index inside the list reads and writes" {
	xs := [10, 20, 30, 40]
	expect_equal(at(xs, 0), 10)?
	expect_equal(at(xs, 3), 40)?
	expect_equal(at(xs, xs.length() - 1), 40)?

	var ys = [1, 2, 3]
	put(ys, 0, 7)
	put(ys, ys.length() - 1, 9)
	expect_equal(ys, [7, 2, 9])?
}

test "an index at or past the end faults, however large" {
	xs := [1, 2, 3]
	message := expect_fault(() => { void at(xs, 3) })?
	expect_contains(message, "index 3 out of range for length 3")?

	big := expect_fault(() => { void at(xs, 18446744073709551615) })?
	expect_contains(big, "index")?

	var zs = [1]
	small := expect_fault(() => { put(zs, 1, 0) })?
	expect_contains(small, "index")?
}

test "set, insert, remove and swap reject an index past the end" {
	var xs = [1, 2, 3]

	set_fault := expect_fault(() => { xs.set(3, 9) })?
	expect_contains(set_fault, "List.set: index must be between 0 and 2, found 3")?

	insert_fault := expect_fault(() => { xs.insert(4, 9) })?
	expect_contains(insert_fault, "List.insert: index must be between 0 and 3, found 4")?

	remove_fault := expect_fault(() => { xs.remove(3) })?
	expect_contains(remove_fault, "List.remove: index must be between 0 and 2, found 3")?

	swap_fault := expect_fault(() => { xs.swap(0, 3) })?
	expect_contains(swap_fault, "List.swap: index must be between 0 and 2, found 3")?

	expect_equal(xs, [1, 2, 3])?
}

test "the last index of an empty list underflows instead of wrapping" {
	empty := List[Int]()
	message := expect_fault(() => { void at(empty, empty.length() - 1) })?
	expect_contains(message, "Int overflow")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
