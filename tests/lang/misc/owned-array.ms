// conform: tags=testing,tier-core
// conform: phase=test
import expect_equal, expect_fault from "@std/test/test.ms"

type Pair {
	name String
	n Int
}

fn joined(a &Array[String, 3]) String {
	var out = ""
	for s in a {
		out += s
	}
	return out
}

test "an array of Strings is read, replaced and walked in place" {
	var a Array[String, 3] = ["a" + "1", "b" + "2", "c" + "3"]
	a[1] = "x" + "y"
	expect_equal(a[1], "xy")?
	expect_equal(a.length(), 3)?
	expect_equal(joined(a), "a1xyc3")?
}

test "an array of records replaces an element and drops the old one" {
	var ps Array[Pair, 2] = [Pair(name: "p" + "1", n: 1), Pair(name: "q" + "2", n: 2)]
	ps[0] = Pair(name: "r" + "3", n: 9)
	expect_equal(ps[0].name, "r3")?
	expect_equal(ps[1].n, 2)?
}

fn make(n Int) Array[String, 2] {
	return [n.to_string() + "a", n.to_string() + "b"]
}

fn pass_on(n Int) Array[String, 2] {
	a := make(n)
	return a
}

fn pairs() Array[Pair, 2] => [Pair(name: "p" + "1", n: 1), Pair(name: "q" + "2", n: 2)]

test "a function returns an array into the caller's storage" {
	m := pass_on(7)
	expect_equal(m[0], "7a")?
	expect_equal(m[1], "7b")?
	expect_equal(pairs()[1].name, "q2")?
}

test "an index past the length faults" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	i := 2
	message := expect_fault(() => print(a[i]))?
	expect_equal(message.contains("out of range"), true)?
}

test "clone copies every element and the copies are independent" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	var b = a.clone()
	b[0] = "z" + "z"
	expect_equal(a[0], "a1")?
	expect_equal(b[0], "zz")?
	expect_equal(b[1], "b2")?
}

test "a closure borrows an array" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	f := () => a.length()
	expect_equal(f(), 2)?
}

type Board {
	name String
	cells Array[String, 3]
}

type Dot {
	x Int
}

type Sheet {
	dots Array[Dot, 2]
	title String
}

type Game {
	board Board
	turn Int
}

fn make_board(n Int) Board {
	return Board(
		name: "b" + n.to_string(),
		cells: [n.to_string() + "a", n.to_string() + "b", n.to_string() + "c"]
	)
}

fn mark(var b &Board, i Int) Void {
	b.cells[i] += "!"
}

fn reset(var b &Board) Void {
	b.cells = ["r" + "1", "r" + "2", "r" + "3"]
}

fn first_len(b &Board) Int => (b.cells[0].length().to_int() or 0)

test "an array field is stored in its record and indexed in place" {
	var b = make_board(1)
	mark(b, 1)
	expect_equal(first_len(b), 2)?
	expect_equal(b.cells[1], "1b!")?
	expect_equal(b.cells.length(), 3)?
	b.cells[2] = "z" + "z"
	expect_equal(b.cells[2], "zz")?
}

test "assigning an array field replaces its elements" {
	var b = make_board(2)
	reset(b)
	expect_equal(b.cells[0], "r1")?
	b.cells = ["s" + "1", "s" + "2", "s" + "3"]
	expect_equal(b.cells[2], "s3")?
}

test "a record with an array of plain records is freed too" {
	var s = Sheet(dots: [Dot(x: 1), Dot(x: 2)], title: "t" + "1")
	s.dots[0] = Dot(x: 7)
	expect_equal(s.dots[0].x + s.dots[1].x, 9)?

	copy := s.clone()
	expect_equal(copy.dots[0].x, 7)?
}

test "a record clone copies the array and a record nests one" {
	var g = Game(board: make_board(3), turn: 1)
	g.board.cells[0] = "n" + "w"

	h := g.clone()
	g.board.cells[0] = "o" + "ld"
	expect_equal(h.board.cells[0], "nw")?
	expect_equal(g.board.cells[0], "old")?
	g.board.cells = ["x" + "1", "x" + "2", "x" + "3"]
	expect_equal(g.board.cells[1], "x2")?
}

test "records with array fields live in a list and are walked" {
	var boards List[Board] = []
	for i in 0..4 {
		boards.append(make_board(i))
	}

	var seen = ""
	for b in boards {
		for c in b.cells {
			seen += c
		}
	}
	expect_equal(seen.length(), 4 * 3 * 2)?
	boards.remove(0)
	boards[0] = make_board(9)
	expect_equal(boards[0].cells[2], "9c")?
}

test "building and dropping a hundred thousand records leaves nothing live" {
	var total UInt = 0

	for i in 0..100000 {
		b := make_board(i)
		total = total + b.name.length() + b.cells[2].length()
	}

	expect_equal(total, 1177780)?
}

type View {
	cells &Array[String, 2]
}

test "a borrowed array field shares the owner's storage and frees nothing" {
	a Array[String, 2] := ["a" + "1", "b" + "2"]
	v := View(cells: a)
	expect_equal(v.cells[1], "b2")?
}

test "arrays and records holding them compare and hash elementwise" {
	a Array[String, 2] := ["a" + "1", "b"]
	b Array[String, 2] := ["a" + "1", "b"]
	c Array[String, 2] := ["a" + "1", "c"]
	expect_equal(a == b, true)?
	expect_equal(a == c, false)?
	expect_equal(a != c, true)?

	x := make_board(1)
	y := make_board(1)
	expect_equal(x == y, true)?
	expect_equal(x == make_board(2), false)?

	var seen Set[Board] = Set()
	seen.add(x)
	expect_equal(seen.contains(y), true)?
	expect_equal(seen.contains(make_board(2)), false)?
}

test "fill builds every element and the original moves into the last slot" {
	nums := Array[Int, 4](fill: 7)
	expect_equal(nums[3] + nums.length(), 11)?

	names := Array[String, 3](fill: "k" + "k")
	var names2 = names.clone()
	names2[0] = "z" + "z"
	expect_equal(names[0], "kk")?
	expect_equal(names2[0], "zz")?
	expect_equal(names[2], "kk")?

	dots := Array[Dot, 2](fill: Dot(x: 4))
	expect_equal(dots[0].x + dots[1].x, 8)?

	one := Array[String, 1](fill: "o" + "k")
	expect_equal(one[0], "ok")?

	b := Board(name: "f" + "b", cells: Array[String, 3](fill: "c" + "c"))
	expect_equal(b.cells[1], "cc")?
}

test "a hundred thousand filled arrays leave nothing live" {
	var total UInt = 0

	for i in 0..100000 {
		a := Array[String, 3](fill: i.to_string())
		total += a[2].length()
	}

	expect_equal(total, 488890)?
}
