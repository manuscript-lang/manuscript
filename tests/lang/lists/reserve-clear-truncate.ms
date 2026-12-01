// conform: tags=lists,maps,sets,stdlib-testing,testing,tier-stdlib
// conform: phase=test,parse
import expect_equal, expect_true from "@std/test/test.ms"

test "list clear and truncate drop elements and allow refilling" {
	var xs = ["a", "b", "c", "d"]
	xs.truncate(10)
	expect_equal(xs.length(), 4)?
	xs.truncate(2)
	expect_equal(xs, ["a", "b"])?
	xs.truncate(0)
	expect_true(xs.is_empty())?
	xs.append("z")
	xs.clear()
	expect_true(xs.is_empty())?
	xs.append("y")
	expect_equal(xs, ["y"])?
}

test "clear and truncate work on lists of owned values" {
	var rows = [[1, 2], [3], [4, 5, 6]]
	rows.truncate(2)
	expect_equal(rows, [[1, 2], [3]])?
	rows.clear()
	expect_true(rows.is_empty())?
}

test "map and set reserve leave the entries alone" {
	var m = Map[String, Int]()
	m.reserve(64)
	m.add("a", 1)
	expect_equal(m.length(), 1)?

	var s = Set[Int]()
	s.reserve(64)
	s.reserve(0)
	s.add(7)
	expect_equal(s.length(), 1)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
