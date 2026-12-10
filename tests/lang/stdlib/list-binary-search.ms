// conform: tags=testing,tier-io
// conform: phase=test
import (
	SearchResult from "@std/collections/collections.ms",
	panic from "@std/core.ms",
	append_file, read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_ok, expect_true from "@std/test/test.ms",
)

fn linear_search[T Comparable](values &List[T], target &T) SearchResult {
	for i in 0..values.length() {
		order := values[i].compare(target)
		if order >= 0 { return SearchResult(i, order == 0) }
	}

	return SearchResult(values.length(), false)
}

fn check_search[T Comparable](values &List[T], target &T) Void! {
	expected := linear_search(values, target)
	actual := values.binary_search(target)
	expect_equal(actual.index, expected.index)?
	expect_equal(actual.found, expected.found)?
}

// Equality is by key, so equal keys can have different payloads.
type Key {
	value Int
	label String
}

fn Key.compare(other &Key) Int {
	return self.value.compare(other.value)
}

type Counted {
	value Int
	comparisons String
}

fn Counted.compare(other &Counted) Int {
	void append_file(self.comparisons, "x").wait()
	return self.value.compare(other.value)
}

test "binary search reports the first duplicate or insertion position" {
	values := [1, 3, 3, 3, 5]
	for target in -1..8 {
		check_search(values, target)?
	}
	expect_equal(values.binary_search(3).index, 1)?
	expect_equal(values.binary_search(4).index, 4)?
	expect_equal(values, [1, 3, 3, 3, 5])?
	check_search(List[Int](), 0)?

	for target in 0..3 {
		check_search([1], target)?
		check_search([1, 1, 1, 1], target)?
	}

	var inserted = values.clone()
	missing := inserted.binary_search(4)
	inserted.insert(missing.index, 4)
	expect_equal(inserted, [1, 3, 3, 3, 4, 5])?
}

test "binary search handles full-width extrema and sized numbers" {
	minimum := -9223372036854775808
	maximum := 9223372036854775807
	values := [minimum, minimum, -1, 0, maximum]
	for target in [minimum, minimum + 1, -1, 0, 1, maximum - 1, maximum] {
		check_search(values, target)?
	}

	narrow List[Int8] := [-128, -1, 0, 127]
	target Int8 := -1
	check_search(narrow, target)?

	unsigned List[UInt64] := [0, 9223372036854775808, 18446744073709551615]
	large UInt64 := 18446744073709551615
	check_search(unsigned, large)?
	check_search(["", "apple", "apple", "pear"], "apple")?
	check_search(["", "apple", "pear"], "fig")?
	check_search(["", "apple", "pear"], "z")?
}

test "binary search uses Comparable equality and works through a generic bound" {
	values := [Key(3, "last"), Key(1, "first"), Key(1, "second")].sorted()
	result := values.binary_search(Key(1, "different payload"))
	expect_true(result.found)?
	expect_equal(result.index, 0)?
	expect_equal(values[result.index].label, "first")?
	check_search(values, Key(2, "missing"))?
}

// Lists are sorted before searching: search does not scan to validate this
// precondition.
test "binary search agrees with a linear oracle over sorted duplicate-heavy lists" {
	for length in 0..65 {
		for seed in 0..13 {
			values := (0..length).map(i => (i * 17 + seed * 7) % 23 - 11).sorted()
			for target in -12..13 {
				check_search(values, target)?
			}
		}
	}
}

test "binary search matches sorted Float ordering including NaN and signed zero" {
	nan := 0.0 / 0.0
	infinity := 1.0 / 0.0
	values := [nan, 2.0, -0.0, -infinity, nan, 0.0, infinity, -1.0].sorted()
	for target in [-infinity, -2.0, -1.0, -0.0, 0.0, 1.0, infinity, nan] {
		check_search(values, target)?
	}
	expect_equal(values.binary_search(nan).index, 6)?
	expect_true(values.binary_search(nan).found)?
	expect_equal(values.binary_search(0.0).index, 2)?
	expect_equal([nan, nan].binary_search(nan).index, 0)?
	expect_equal([0.0, infinity].binary_search(nan).index, 2)?
	expect_true(not [0.0, infinity].binary_search(nan).found)?

	narrow List[Float32] := [
		0.0, 1.0, (nan.to_float32() or panic("called get() on null"))
	]
	narrow_nan Float32 := nan.to_float32() or panic("called get() on null")
	check_search(narrow, narrow_nan)?
}

fn count(path &String) UInt {
	read := read_file(path).wait()
	if bytes := read { return bytes.length() }

	return 0
}

test "binary search uses logarithmically many comparisons" {
	tmp := expect_ok(temporary("ms-bs-"))?
	comparisons := f"{tmp.path()}/count"
	lengths List[UInt] := [0, 1, 2, 3, 4, 7, 8, 31, 32, 255, 1024, 65536]

	for length in lengths {
		values := (0..length).map(
			i => Counted((i / 3 * 2).to_int() or 0, comparisons.clone())
		)
		var budget UInt = 1
		var remaining = length

		while remaining > 0 {
			budget += 1
			remaining /= 2
		}

		n := length.to_int() or 0

		for target in [-1, 0, n / 3, n / 2, n] {
			write_file(comparisons.clone(), "", true).wait()?

			result := values.binary_search(Counted(target, comparisons.clone()))
			used := count(comparisons.clone())
			expect_true(used <= budget)?
			if length == 0 {
				expect_equal(used, 0)?
			}
			expect_true(result.index <= length)?
		}
	}
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
