// conform: tags=lists,mutation,stdlib-collections,stdlib-testing,testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

test "insert and remove shift the tail for every element kind" {
	var numbers = [1, 2, 3]
	numbers.insert(0, 0)
	numbers.insert(numbers.length() - 1, 9)
	numbers.insert(5, 4)
	numbers.remove(1)
	numbers.remove(numbers.length() - 1)
	expect_equal(numbers, [0, 2, 9, 3])?

	var words = ["a", "b"]
	words.insert(1, "z")
	words.remove(0)
	expect_equal(words, ["z", "b"])?

	var rows List[List[Int]] = [[1], [2]]
	row := [7, 7]
	rows.insert(1, row.clone())
	rows.remove(0)
	expect_equal(rows, [[7, 7], [2]])?
	expect_equal(row, [7, 7])?
}

test "an inserted element is independent of its source" {
	var rows List[List[Int]] = []
	var row = [1]
	rows.insert(0, row.clone())
	row.append(2)
	expect_equal(rows, [[1]])?
	expect_equal(row, [1, 2])?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
