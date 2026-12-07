// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable, panic from "@std/core.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_false, expect_ok, expect_true from "@std/test/test.ms",
)

type Counter {
	count Int
}

type Resource {
	marker String
}

// Cleanup runs on the resource's own copy, so a marker file is how a caller observes
// it.
fn move Resource.close() Void! {
	_written := write_file(self.marker, "closed", true).wait()
}

fn closed(marker String) Bool => read_file(marker).wait().is_ok()

fn identity[T](value T) T => return value

fn amount(text, marker String) Int! {
	_resource := Resource(marker: marker.clone())

	cents := match text.parse_int() {
		value => {
			value
		}
		null => {
			return error(cause: Error("Invalid amount"))
		}
	}

	return ok(value: cents + 1)
}

fn early(value Int?) Int {
	number := match value {
		number => number
		null => return 9
	}

	return number + 1
}

fn all_return(value Int?) Int {
	_unreachable := match value {
		number => return number
		null => return 9
	}
}

fn tick(var counter Counter) Int! {
	expect_equal(counter.count, 1)?
	counter.count += 1
	return ok(0)
}

fn values(var counter Counter) List[Int] {
	counter.count += 1
	return [7, 8]
}

test "indexing and generic applications coexist" {
	items := [10, 20]
	index := 1
	indices := [0, 1]
	var counter = Counter(count: 0)
	expect_false((items[0] != 10 or items[index] != 20 or items[-1] != 20))?
	expect_false(items[indices[index]] != 20 or items[index - 1] != 10)?
	expect_false(items[counter.count] != 10 or [items.clone()][0][1] != 20)?
	(expect_false(values(counter)[(tick(counter)?)] != 7 or counter.count != 2)?)
	expect_equal(identity[Int](items[0]), 10)?

	callbacks List[fn(Int) Int] := [identity[Int]]
	expect_false(callbacks[0](2) != 2 or callbacks[indices[0]](3) != 3)?
}

test "empty list constructors have fresh typed storage" {
	var empty = List[String]()
	contextual List[Int] := List()
	other := List[String]()
	empty.append("a")
	(
		expect_false(
			empty[
				0
			] != "a" or not other.is_empty() or not contextual.is_empty()
		)?
	)

	map := Map[String, Int]()
	expect_equal(map.length(), 0)?
}

test "string concatenation and scalar ordering" {
	lines := ["a", "b"]
	expect_equal(lines.join("\n") + "\n", "a\nb\n")?
	(
		expect_true(
			(
				"" < "a"
				and "a" < "aa"
				and "é" > "z"
				and "a" <= "a"
				and "a" >= "a"
			)
		)?
	)
	expect_false("a" < "a" or "a" > "a" or "b" <= "a" or "a" >= "b")?
	expect_false("" + "value" != "value" or "value" + "" != "value")?
	expect_true("\u{e000}" < "\u{10000}")?

	sorted := ["z", "a", "b"].sorted(
		fn(left, right String) Int {
			if left < right { return -1 } if left > right { return 1 } return 0
		}
	)

	expect_equal(sorted, ["a", "b", "z"])?
}

test "match expressions preserve returns and cleanup" {
	present Int? := 4
	absent Int? := null
	(
		expect_false(
			early(present) != 5 or early(absent) != 9 or all_return(
				present
			) != 4
		)?
	)

	var temporary = expect_ok(temporary("manuscript-match-"))?
	dir := temporary.path()
	parsed := amount(text: "3", marker: f"{dir}/parsed")
	expect_false(parsed != Result[Int, Error].ok(value: 4))?
	expect_true(closed(f"{dir}/parsed"))?

	invalid := amount(text: "invalid", marker: f"{dir}/invalid")
	(expect_false(invalid != Result[Int, Error].error(cause: Error("Invalid amount")))?)
	expect_true(closed(f"{dir}/invalid"))?
	temporary.close()?

	nested := match present {
		value => {
			// manuscript:allow-nested-match regression for nested expression values and the absent branch
			match absent {
				other => value + other
				null => value
			}
		}
		null => 0
	}

	expect_equal(nested, 4)?

	contextual List[Int] := match absent {
		value => [value]
		null => []
	}

	expect_equal(contextual.length(), 0)?

	result := identity[Int](
		match present {
			value => value
			null => 0
		}
	)
	expect_equal(result, 4)?

	callback := fn(value Int?) Int {
		number := match value {
			number => number
			null => return 42
		}

		return number
	}

	expect_equal(callback(absent), 42)?
}

test "indexes read elements and get supplies defaults" {
	values := [1, 2]
	expect_equal(values.get_or(2, 0), 0)?
	expect_equal(values.get_or(-3, 0), 0)?
	expect_equal(values.get_or(-9223372036854775808, 0), 0)?
	expect_false(values[0] != values[0] or values[-1] != values[-1])?
	expect_equal(List[Int]().get_or(0, 7), 7)?
}

test "match blocks produce their final value" {
	present Int? := 5

	result := match present {
		value => {
			doubled := value * 2
			doubled + 1
		}
		null => 0
	}

	expect_equal(result, 11)?

	var count = 0

	while true {
		count += 1

		match present {
			value => {
				if count < value { continue }

				break
			}
			null => break
		}
	}

	expect_equal(count, 5)?
}

test "contextual values infer from later arms" {
	present Int? := 5

	optional Int? := match present {
		null => null
		value => value
	}

	expect_equal(optional or panic("called get() on null"), 5)?

	list := match present {
		null => []
		value => [value]
	}

	expect_equal(list[0], 5)?
}

fn returned_argument(var counter Counter) Int! {
	absent Int? := null
	return ok(
		combine(
			first: match absent {
				value => value
				null => return ok(17)
			},
			second: (tick(counter)?),
		)
	)
}

fn combine(first, second Int) Int => return first + second

fn propagated(text String) Int! {
	result := match text.parse_int() {
		value => {
			Result[Int, Error].ok(value: value)?
		}
		null => {
			Result[Int, Error].error(cause: Error("missing"))?
		}
	}

	return ok(value: result)
}

fn returned_loop(value Int?) Int {
	var index = 0

	while true {
		if index > 1 { return 23 }

		match value {
			_number => {
				index += 1
				continue
			}
			null => break
		}
	}

	return 24
}

test "expression exits preserve caller boundaries and evaluation order" {
	var counter = Counter(count: 0)
	expect_false((returned_argument(counter)?) != 17 or counter.count != 0)?
	expect_equal(propagated("3"), Result[Int, Error].ok(value: 3))?
	expect_equal(propagated("no"), Result[Int, Error].error(cause: Error("missing")))?

	present Int? := 1
	absent Int? := null
	expect_false(returned_loop(present) != 23 or returned_loop(absent) != 24)?

	var iterations = 0

	while true {
		value := match present {
			number => {
				while iterations < 3 {
					iterations += 1
					if iterations == 2 { continue }
					if iterations == 3 { break }
				}
				number
			}
			null => break
		}

		if value == 1 { break }
	}

	expect_equal(iterations, 3)?
}

fn condition_exit(value Int?) Int {
	while true {
		while (
			match value {
				_number => true
				null => break
			}
		) {
			return 1
		}
	}

	return 2
}

test "match in a loop header exits its lexical enclosing loop" {
	absent Int? := null
	expect_equal(condition_exit(absent), 2)?
}

test "indexing preserves zero and nested optionals" {
	numbers := [0]
	expect_false(numbers[0] != 0 or numbers.get_or(0, 99) != 0)?

	nested List[Int?] := [null, 0]
	(
		expect_false(
			(nested[0] != null) or (
				nested[1]
				or panic("called get() on null")
			) != 0
		)?
	)
}

fn observed_optional(var counter Counter) Int? {
	counter.count += 1
	return 5
}

test "match evaluates its input once and only the selected arm" {
	var counter = Counter(count: 0)

	result := match observed_optional(counter) {
		value => {
			counter.count += 10
			value + 1
		}
		null => {
			counter.count += 100
			0
		}
	}

	expect_false(result != 6 or counter.count != 11)?
}

fn inline_match(value Int?) Int => match value {
	number => number
	null => 0
}

test "match composes with inferred callbacks and map literals" {
	values List[Int?] := [3, null]
	mapped := values.map(
		value => match value {
			number => number + 1
			null => 0
		}
	)
	expect_false(mapped[0] != 4 or mapped[1] != 0)?

	lookup := {
		"value": match values[0] {
			number => number
			null => 0
		}
	}
	expect_equal(lookup["value"], 3)?
	expect_false(inline_match(null) != 0 or inline_match(5) != 5)?
}
// expect-exit: 1
// expect-tests: passed=0 failed=0
