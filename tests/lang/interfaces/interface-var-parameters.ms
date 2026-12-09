// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	ReadStream, Transform, WriteStream, through from "@std/io/io.ms",
	collect, from_list from "@std/io/streams.ms",
	expect_equal from "@std/test/test.ms",
)

type Acc {
	items List[Int]
}

// An interface operation changes a caller's value through a `var` parameter.
interface Step {
	var fn step(value Int, var out Acc) Void!
}

type Doubler {
	count Int
}

fn var Doubler.step(value Int, var out Acc) Void! {
	self.count += 1
	out.items.append(value * 2)
}

// Declares `var` but only reads it: the caller's value is unchanged.
type Reader {
	seen Int
}

fn var Reader.step(value Int, var out Acc) Void! {
	self.seen += (out.items.length().to_int() or 0) + value
}

type Holder {
	step Step
	acc Acc
}

// The argument is a field of the receiver's owner: it changes in place.
fn var Holder.run(value Int) Void! {
	return self.step.step(value, self.acc)
}

test "a var parameter on an interface operation writes back to a local" {
	var acc = Acc([])
	var d Step = Doubler(0)
	for i in 0..3 { d.step(i, acc)? }

	var r Step = Reader(0)
	r.step(5, acc)?
	expect_equal(acc.items, [0, 2, 4])?
}

test "a var field argument writes back to its record" {
	var h = Holder(Doubler(0), Acc([1]))
	h.run(4)?
	h.run(5)?
	expect_equal(h.acc.items, [1, 8, 10])?
}

// Writes each word of a line, and the count of words at the end.
type Words {
	count Int
}

fn var Words.step(move value String, var out List[String]) Void! {
	for word in value.split(" ") {
		self.count += 1
		out.append(word.clone())
	}
}

fn var Words.finish(var out List[String]) Void! {
	out.append(f"{self.count}")
}

test "a transform writes zero or more items per input and more at the end" {
	words := through[String, String](from_list(["a b", "", "c"]), Words(0))
	expect_equal(collect(words)?, ["a", "b", "", "c", "4"])?
}

// Writes an item, then fails on a negative input.
type Checked {
	unused Bool = false
}

fn var Checked.step(move value Int, var out List[Int]) Void! {
	out.append(value)
	if value < 0 { return error(Error("negative", kind: "EBADMSG")) }
}

fn var Checked.finish(var out List[Int]) Void! {
	return ok()
}

test "a failed step's partial output is dropped and the failure is the next item" {
	var s = through[Int, Int](from_list([1, -2, 3]), Checked())
	var seen List[Int] = []
	var failed = false

	while true {
		item := s.next()

		if item.is_error() {
			failed = true
			break
		}

		if item.get() == null { break }

		seen.append(item.get() or 0)
	}

	expect_equal(seen, [1])?
	expect_equal(failed, true)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
