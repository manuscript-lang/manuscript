// conform: tags=records,lists,closures,mutation,tier-io,testing
// conform: phase=test
import (
	FileHandle, OpenMode, open, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

// Two or more `var` arguments that are different fields of one owned variable move out
// of it, change in the callee and move back, like a single `var` field. A native handle
// has one owner, so a copy of a field faults.
type Pair {
	front List[FileHandle] = []
	back List[FileHandle] = []
}

fn shift(var from, to List[FileHandle]) Void {
	value := from.pop()
	if value != null {
		to.append(value)
	}
}

fn var Pair.rebalance() Void {
	shift(self.front, self.back)
}

type Words {
	a List[String] = []
	b List[String] = []
	count Int = 0
	c List[String] = []
}

fn move_word(var from, to List[String]) Void {
	value := from.pop()
	if value != null {
		to.append(value)
	}
}

fn tally(
	var from List[String],
	var count Int,
	var to List[String],
	seen List[String],
) Void {
	count += seen.length()

	value := from.pop()
	if value != null {
		to.append(value)
	}
}

fn var Words.step() Void {
	move_word(self.a, self.b)
	tally(self.a, self.count, self.c, self.b)
}

test "native handles move between two fields of self" {
	root := expect_ok(temporary("manuscript-var-fields-"))?
	path := f"{root.path()}/f"
	_written := expect_ok(write_file(path, "x").wait())?
	var pair = Pair()
	pair.front.append(expect_ok(open(path, OpenMode.Read))?)
	pair.rebalance()
	expect_equal(pair.front.length(), 0)?
	expect_equal(pair.back.length(), 1)?
}

test "native handles move between two fields of a local" {
	root := expect_ok(temporary("manuscript-var-fields-"))?
	path := f"{root.path()}/f"
	_written := expect_ok(write_file(path, "x").wait())?
	var pair = Pair()
	pair.front.append(expect_ok(open(path, OpenMode.Read))?)
	shift(pair.front, pair.back)
	shift(pair.back, pair.front)
	expect_equal(pair.front.length(), 1)?
	expect_equal(pair.back.length(), 0)?
}

test "three fields change together and a borrowed field argument reads the current value" {
	var words = Words()
	words.a.append("x")
	words.a.append("y")
	words.a.append("z")
	words.step()
	expect_equal(words.a, ["x"])?
	expect_equal(words.b, ["z"])?
	expect_equal(words.count, 1)?
	expect_equal(words.c, ["y"])?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
