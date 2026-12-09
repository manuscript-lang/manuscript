// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn row(width, seed Int) List[Int] {
	var cells = List[Int]()
	cells.append(seed)

	var j = 0

	while j < width {
		if j % 2 == 0 {
			cells.append(j)
		} else {
			cells.append(-j)
		}

		j += 1
	}

	return cells
}

fn table(n Int) List[Int] {
	var prev = List[Int]()
	var j = 0

	while j <= n {
		prev.append(j)
		j += 1
	}

	for k in [1, 2, 3] {
		var cur = List[Int]()
		var at UInt = 0

		while at < prev.length() {
			cur.append(prev[at] + k)
			at += 1
		}

		prev = cur
	}

	return prev
}

test "lists filled by counted loops keep their items" {
	expect_equal(row(5, 9), [9, 0, -1, 2, -3, 4])?
	expect_equal(row(0, 1), [1])?
	expect_equal(row(-4, 2), [2])?
	expect_equal(table(3), [6, 7, 8, 9])?
	expect_equal(table(-1), List[Int]())?
}

test "a list grows past the reserved size" {
	wide := row(1100000, 0)
	expect_equal(wide.length(), 1100001)?
	expect_equal(wide[1099999], 1099998)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
