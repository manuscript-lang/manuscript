// conform: tags=testing,tier-core
// conform: phase=test
import expect_equal, expect_fault from "@std/test/test.ms"

type Board {
	cells Array[Int, 9]
}

fn total(a &Array[Int, 3]) Int {
	return a[0] + a[1] + a[2]
}

fn make() Array[Int, 3] => [4, 5, 6]

fn bump(var a &Array[Int, 3]) Void {
	a[0] = 99
}

test "an array lives in a local, a field, a parameter and a result" {
	var board = Board(cells: [0, 0, 0, 0, 0, 0, 0, 0, 0])
	board.cells[4] = 7
	expect_equal(board.cells[4], 7)?
	expect_equal(board.cells.length(), 9)?
	expect_equal(total(make()), 15)?
}

test "var parameters change the caller's array in place, clone copies" {
	var a Array[Int, 3] = [1, 2, 3]
	var copy = a.clone()
	bump(a)
	copy[2] = 7
	expect_equal(a[0], 99)?
	expect_equal(copy[0], 1)?
	expect_equal(copy[2], 7)?
	expect_equal(a[2], 3)?
}

test "for walks every element and nested arrays index in order" {
	grid Array[Array[Int, 2], 2] := [[1, 2], [3, 4]]
	var sum = 0
	for row in grid {
		for x in row {
			sum += x
		}
	}
	expect_equal(sum, 10)?
	expect_equal(grid[1][0], 3)?
}

test "arrays compare by contents" {
	a Array[Int, 3] := [4, 5, 6]
	expect_equal(a == make(), true)?
	expect_equal(a == total_array(), false)?
}

fn total_array() Array[Int, 3] => [1, 2, 3]

test "an index past the length faults" {
	a Array[Int, 3] := [1, 2, 3]
	i := 3
	message := expect_fault(() => print(a[i]))?
	expect_equal(message.contains("out of range"), true)?
}

fn sum[N](a &Array[Int, N]) Int {
	var total = 0
	for x in a {
		total += x
	}
	return total
}

fn first[T, N](a &Array[T, N]) T => a[0]

test "a function is generic over the length and the element type" {
	three Array[Int, 3] := [1, 2, 3]
	five Array[Int, 5] := [1, 1, 1, 1, 1]
	floats Array[Float, 2] := [1.5, 2.5]
	expect_equal(sum(three), 6)?
	expect_equal(sum(five), 5)?
	expect_equal(first(floats), 1.5)?
}
